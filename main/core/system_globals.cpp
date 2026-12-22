#include "system_globals.h"

#include <stdio.h>
#include "board_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "motion_config.h"
#include "network_config.h"

static const char *kPowerTag = "POWER_STATE";

SystemGlobals::SystemGlobals() {
    namespace motion_cfg = leap_config::motion;
    runtime.microros_agent_port = leap_config::network::kDefaultMicroRosAgentPort;
    snprintf(runtime.microros_agent_ip, sizeof(runtime.microros_agent_ip), "%s",
             leap_config::network::kDefaultMicroRosAgentIp);
    snprintf(runtime.device_name, sizeof(runtime.device_name), "%s", "Maturo_UNKNOWN");
    control.speed_pid = {motion_cfg::kDefaultSpeedKp, motion_cfg::kDefaultSpeedKi, motion_cfg::kDefaultSpeedKd};
    control.position_pid = {motion_cfg::kDefaultPositionKp, motion_cfg::kDefaultPositionKi, motion_cfg::kDefaultPositionKd};
    flags.idle_sleep_timeout_ms = leap_config::board::kDefaultIdleSleepTimeoutMs;
    flags.last_activity_ms = system_uptime_ms();
}

SystemGlobals& SystemGlobals::Instance() {
    static SystemGlobals instance;
    return instance;
}

SystemGlobals& system_globals() {
    return SystemGlobals::Instance();
}

uint32_t system_uptime_ms(void) {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

void system_mark_activity(void) {
    system_globals().flags.last_activity_ms = system_uptime_ms();
}

void system_enter_sleep(const char *reason) {
    auto &flags = system_globals().flags;
    if (!flags.sleep_mode) {
        flags.sleep_mode = true;
        flags.motion_busy = false;
        ESP_LOGI(kPowerTag, "Entering sleep mode (%s)", reason != nullptr ? reason : "unknown");
    }
}

void system_wake_up(const char *reason) {
    auto &flags = system_globals().flags;
    const bool was_sleeping = flags.sleep_mode;
    flags.sleep_mode = false;
    flags.last_activity_ms = system_uptime_ms();
    if (was_sleeping) {
        ESP_LOGI(kPowerTag, "Waking up from sleep mode (%s)", reason != nullptr ? reason : "unknown");
    }
}

bool SystemGlobals::IsWifiCommModeValid(WifiCommMode mode) {
    return mode == WifiCommMode::kMavlinkUdp ||
           mode == WifiCommMode::kMicroRos ||
           mode == WifiCommMode::kMavlinkUart ||
           mode == WifiCommMode::kMicroRosUart;
}

WifiCommMode SystemGlobals::NextWifiCommMode(WifiCommMode mode) {
    switch (mode) {
    case WifiCommMode::kMicroRos:
        return WifiCommMode::kMicroRosUart;
    case WifiCommMode::kMicroRosUart:
        return WifiCommMode::kMavlinkUdp;
    case WifiCommMode::kMavlinkUdp:
        return WifiCommMode::kMavlinkUart;
    case WifiCommMode::kMavlinkUart:
    default:
        return WifiCommMode::kMicroRos;
    }
}

const char *SystemGlobals::WifiCommModeToRuntimeValue(WifiCommMode mode) {
    switch (mode) {
    case WifiCommMode::kMicroRos:
        return "micro_ros";
    case WifiCommMode::kMavlinkUdp:
        return "mavlink_udp";
    case WifiCommMode::kMavlinkUart:
        return "uart_mavlink";
    case WifiCommMode::kMicroRosUart:
        return "microros_uart";
    default:
        return "unknown";
    }
}

const char *SystemGlobals::WifiCommModeToDisplayName(WifiCommMode mode) {
    switch (mode) {
    case WifiCommMode::kMicroRos:
        return "micro-ROS";
    case WifiCommMode::kMavlinkUdp:
        return "MAVLink UDP";
    case WifiCommMode::kMavlinkUart:
        return "MAVLink UART";
    case WifiCommMode::kMicroRosUart:
        return "micro-ROS UART";
    default:
        return "Unknown";
    }
}
