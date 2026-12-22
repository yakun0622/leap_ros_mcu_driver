#include "microros_internal.h"
#include "app_runtime.h"
#include "board_config.h"
#include "camera_i2c_client.h"
#include "cJSON.h"
#include "esp_system.h"

namespace microros {

void handle_cmd_vel(const geometry_msgs__msg__Twist *msg) {
    if (msg == nullptr || system_globals().queues.motion_cmd == nullptr) {
        return;
    }

    MotionMsg cmd = {};
    cmd.source = MOTION_SRC_MICROROS;
    cmd.control_mode = 0;
    cmd.target_vx = static_cast<float>(msg->linear.x * 1000.0);
    cmd.target_vy = static_cast<float>(msg->linear.y * 1000.0);
    cmd.target_wz = static_cast<float>(msg->angular.z);
    xQueueOverwrite(system_globals().queues.motion_cmd, &cmd);
    system_globals().flags.emergency_stop = false;
}

static void copy_host_info_field(char *out, size_t out_size, const char *start, size_t len) {
    if (out == nullptr || out_size == 0) {
        return;
    }
    const size_t copy_len = len < out_size - 1 ? len : out_size - 1;
    if (copy_len > 0 && start != nullptr) {
        memcpy(out, start, copy_len);
    }
    out[copy_len] = '\0';
}

static bool extract_host_info_token(const char *text, const char *key, char *out, size_t out_size) {
    if (text == nullptr || key == nullptr || out == nullptr || out_size == 0) {
        return false;
    }

    const char *start = strstr(text, key);
    if (start == nullptr) {
        out[0] = '\0';
        return false;
    }
    start += strlen(key);

    const char *end = start;
    while (*end != '\0' && *end != ' ' && *end != ',' && *end != ';') {
        ++end;
    }
    copy_host_info_field(out, out_size, start, static_cast<size_t>(end - start));
    return out[0] != '\0';
}

void reset_host_info_state() {
    const TargetHostInfo empty = {};
    portENTER_CRITICAL(&system_globals().target_host_info_lock);
    system_globals().runtime.target_host_info = empty;
    portEXIT_CRITICAL(&system_globals().target_host_info_lock);
}

static void wifi_restart_after_sync_task(void *) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGI(kTag, "Restarting MCU to apply updated Wi-Fi credentials");
    esp_restart();
}

static bool handle_wifi_provision_json(const char *text) {
    if (text == nullptr || text[0] != '{') {
        return false;
    }

    cJSON *root = cJSON_Parse(text);
    if (root == nullptr || !cJSON_IsObject(root)) {
        if (root != nullptr) {
            cJSON_Delete(root);
        }
        return false;
    }

    cJSON *cmd_item = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (!cJSON_IsString(cmd_item) || cmd_item->valuestring == nullptr) {
        cJSON_Delete(root);
        return false;
    }

    const char *cmd = cmd_item->valuestring;
    if (strcmp(cmd, "wake") == 0) {
        system_wake_up("ros2_host_info");
        cJSON_Delete(root);
        return true;
    }
    if (strcmp(cmd, "sleep") == 0) {
        system_enter_sleep("ros2_host_info");
        cJSON_Delete(root);
        return true;
    }
    if (strcmp(cmd, "set_sleep_timeout") == 0) {
        cJSON *timeout_item = cJSON_GetObjectItemCaseSensitive(root, "timeout_s");
        if (cJSON_IsNumber(timeout_item)) {
            const int timeout_s = timeout_item->valueint;
            if (timeout_s <= 0) {
                system_globals().flags.idle_sleep_timeout_ms = 0;
            } else {
                uint32_t ms = static_cast<uint32_t>(timeout_s) * 1000U;
                if (ms < leap_config::board::kMinIdleSleepTimeoutMs) {
                    ms = leap_config::board::kMinIdleSleepTimeoutMs;
                } else if (ms > leap_config::board::kMaxIdleSleepTimeoutMs) {
                    ms = leap_config::board::kMaxIdleSleepTimeoutMs;
                }
                system_globals().flags.idle_sleep_timeout_ms = ms;
            }
            system_mark_activity();
            ESP_LOGI(kTag, "Updated idle sleep timeout to %lu ms",
                     static_cast<unsigned long>(system_globals().flags.idle_sleep_timeout_ms));
        }
        cJSON_Delete(root);
        return true;
    }
    if (strcmp(cmd, "reboot_mcu") == 0) {
        ESP_LOGW(kTag, "Rebooting MCU via ROS2 host_info command");
        cJSON_Delete(root);
        app_runtime_restart_after_delay_ms(300);
        return true;
    }
    if (strcmp(cmd, "reboot_camera") == 0) {
        const esp_err_t cam_err = camera_i2c_client_reboot();
        ESP_LOGW(kTag, "Sent I2C REBOOT command to camera (err=%s)", esp_err_to_name(cam_err));
        cJSON_Delete(root);
        return true;
    }
    if (strcmp(cmd, "reboot_all") == 0) {
        const esp_err_t cam_err = camera_i2c_client_reboot();
        ESP_LOGW(kTag, "Rebooting camera (err=%s) and MCU via ROS2 host_info", esp_err_to_name(cam_err));
        cJSON_Delete(root);
        app_runtime_restart_after_delay_ms(600);
        return true;
    }

    if (strcmp(cmd, "set_wifi") != 0) {
        cJSON_Delete(root);
        return false;
    }

    cJSON *ssid_item = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    cJSON *pass_item = cJSON_GetObjectItemCaseSensitive(root, "password");
    cJSON *reboot_item = cJSON_GetObjectItemCaseSensitive(root, "reboot");

    if (!cJSON_IsString(ssid_item) || ssid_item->valuestring == nullptr ||
        ssid_item->valuestring[0] == '\0') {
        ESP_LOGW(kTag, "Ignoring set_wifi command: empty SSID");
        cJSON_Delete(root);
        return true;
    }

    const char *ssid = ssid_item->valuestring;
    const char *password =
        (cJSON_IsString(pass_item) && pass_item->valuestring != nullptr)
            ? pass_item->valuestring
            : "";
    const bool should_reboot =
        !cJSON_IsBool(reboot_item) || cJSON_IsTrue(reboot_item);

    const size_t ssid_len = strlen(ssid);
    const size_t pass_len = strlen(password);
    if (ssid_len > 32 || (pass_len > 0 && pass_len < 8) || pass_len > 64) {
        ESP_LOGW(kTag, "Ignoring set_wifi command: invalid ssid/password length");
        cJSON_Delete(root);
        return true;
    }

    const esp_err_t wifi_err = wifi_save_sta_credentials(ssid, password);
    if (wifi_err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to save Wi-Fi via host_info: %s", esp_err_to_name(wifi_err));
        cJSON_Delete(root);
        return true;
    }

    const esp_err_t cam_err =
        camera_i2c_client_provision_wifi(ssid, password, CAMERA_I2C_PROVISION_WIFI);
    ESP_LOGI(
        kTag,
        "Applied Wi-Fi via ROS2 host_info (ssid=%s, camera_sync=%s, reboot=%s)",
        ssid,
        esp_err_to_name(cam_err),
        should_reboot ? "true" : "false");

    cJSON_Delete(root);

    if (should_reboot) {
        xTaskCreate(wifi_restart_after_sync_task, "wifi_ros_rst", 2048, nullptr, 3, nullptr);
    }
    return true;
}

void handle_host_info(const std_msgs__msg__String *msg) {
    if (msg == nullptr || msg->data.data == nullptr || msg->data.size == 0) {
        return;
    }

    char text[ros_cfg::kHostInfoTextCapacity] = {};
    const size_t text_len = msg->data.size < sizeof(text) - 1 ? msg->data.size : sizeof(text) - 1;
    memcpy(text, msg->data.data, text_len);
    text[text_len] = '\0';

    if (handle_wifi_provision_json(text)) {
        return;
    }

    char hostname[sizeof(system_globals().runtime.target_host_info.hostname)] = {};
    char hostip[sizeof(system_globals().runtime.target_host_info.hostip)] = {};
    const bool has_hostname = extract_host_info_token(text, "hostname=", hostname, sizeof(hostname));
    bool has_hostip = extract_host_info_token(text, "hostip=", hostip, sizeof(hostip));
    if (!has_hostip) {
        has_hostip = extract_host_info_token(text, "ip=", hostip, sizeof(hostip));
    }
    if (!has_hostname || !has_hostip) {
        ESP_LOGW(kTag, "Invalid host_info text: %s", text);
        return;
    }

    TargetHostInfo updated = {};
    updated.valid = true;
    updated.last_update_ms = static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
    copy_host_info_field(updated.hostname, sizeof(updated.hostname), hostname, strlen(hostname));
    copy_host_info_field(updated.hostip, sizeof(updated.hostip), hostip, strlen(hostip));
    copy_host_info_field(updated.text, sizeof(updated.text), text, strlen(text));
    portENTER_CRITICAL(&system_globals().target_host_info_lock);
    system_globals().runtime.target_host_info = updated;
    portEXIT_CRITICAL(&system_globals().target_host_info_lock);
    ESP_LOGI(kTag, "Host info received: hostname=%s hostip=%s text=%s",
             updated.hostname, updated.hostip, updated.text);
}

}  // namespace microros
