#include "igrill.h"

#ifdef USE_ESP32

namespace esphome {
namespace igrill {

static const char *const TAG = "igrill";

void IGrill::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_OPEN_EVT: {
      if (param->open.status == ESP_GATT_OK) {
        ESP_LOGI(TAG, "Connected successfully!");
      }
      break;
    }

    case ESP_GATTC_CONNECT_EVT: {
      if (!is_same_address_(param->connect.remote_bda, this->parent()->get_remote_bda())) {
        ESP_LOGV(TAG, "This ESP_GATTC_CONNECT_EVT is not for me. (remote_bda mismatch");
        break;
      }
      ESP_LOGD(TAG, "Setting encryption");
      esp_ble_set_encryption(param->connect.remote_bda, ESP_BLE_SEC_ENCRYPT);
      break;
    }

    case ESP_GATTC_DISCONNECT_EVT: {
      ESP_LOGW(TAG, "Disconnected!");
      break;
    }

    case ESP_GATTC_SEARCH_CMPL_EVT: {
      if (param->search_cmpl.conn_id != this->parent()->get_conn_id()) {
        ESP_LOGV(TAG, "This ESP_GATTC_SEARCH_CMPL_EVT is not for me. (conn_id mismatch");
        break;
      }
      // Detect IGrill model and get handles for the appropriate number of probes.
      IGrill::detect_and_init_igrill_model_();

      // Get handle for battery level
      this->battery_level_handle_ = get_handle_(BATTERY_SERVICE_UUID, BATTERY_LEVEL_UUID);
      this->value_readers_[this->battery_level_handle_] = &IGrill::read_battery_;

      // Get handle for propane level, if configured
      if (this->propane_level_sensor_ != nullptr) {
        this->propane_level_handle_ = get_handle_(PROPANE_LEVEL_SERVICE_UUID, PROPANE_LEVEL);
        this->value_readers_[this->propane_level_handle_] = &IGrill::read_propane_;
      }

      // Get handles for authentication
      this->app_challenge_handle_ = get_handle_(AUTHENTICATION_SERVICE_UUID, APP_CHALLENGE_UUID);
      this->device_response_handle_ = get_handle_(AUTHENTICATION_SERVICE_UUID, DEVICE_RESPONSE_UUID);
      this->device_challenge_handle_ = get_handle_(AUTHENTICATION_SERVICE_UUID, DEVICE_CHALLENGE_UUID);
      this->value_readers_[this->device_challenge_handle_] = &IGrill::loopback_device_challenge_response_;

      ESP_LOGD(TAG, "Starting authentication process");
      send_authentication_challenge_();

      this->node_state = esp32_ble_tracker::ClientState::ESTABLISHED;
      break;
    }

    case ESP_GATTC_WRITE_CHAR_EVT: {
      if (param->write.conn_id != this->parent()->get_conn_id()) {
        ESP_LOGV(TAG, "This ESP_GATTC_WRITE_CHAR_EVT is not for me. (conn_id mismatch");
        break;
      }
      if (param->write.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Error writing char at handle 0x%x, status=%d", param->write.handle, param->write.status);
        break;
      }
      if (param->write.handle == this->app_challenge_handle_) {
        ESP_LOGD(TAG, "App challenge written");
        request_device_challenge_read_();
        break;
      } else if (param->write.handle == this->device_response_handle_) {
        ESP_LOGD(TAG, "Authentication complete");
        request_temp_unit_read_();
        break;
      } else {
        // Any other successful write (e.g. a threshold/target temperature
        // write) lands here. IMPORTANT: this must break out of the switch.
        // esp_ble_gattc_cb_param_t is a C union - param->write and
        // param->read overlap the same memory. Falling through into the
        // ESP_GATTC_READ_CHAR_EVT case below (as upstream did) reinterprets
        // uninitialized write-event memory as a read-event's value pointer,
        // which crashes (LoadProhibited) as soon as it's dereferenced.
        ESP_LOGD(TAG, "Write completed successfully for handle 0x%x", param->write.handle);
        if (param->write.handle == this->temperature_unit_handle_) {
          // The unit was changed on the device: read it back so the select entity and the log show what it took.
          request_temp_unit_read_();
        }
        break;
      }
    }

    case ESP_GATTC_READ_CHAR_EVT: {
      if (param->read.conn_id != this->parent()->get_conn_id()) {
        ESP_LOGV(TAG, "This ESP_GATTC_READ_CHAR_EVT is not for me. (conn_id mismatch");
      } else if (param->read.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Error reading char at handle 0x%x, status=%d", param->read.handle, param->read.status);
      } else {
        if (value_readers_.count(param->read.handle)) {
          ESP_LOGV(TAG, "Read char event received for handle: 0x%x", param->read.handle);
          (this->*value_readers_[param->read.handle])(param->read.value, param->read.value_len);
        } else {
          ESP_LOGD(TAG, "No read function defined for handle: 0x%x", param->read.handle);
        }
      }
      break;
    }

    default:
      break;
  }
}

void IGrill::detect_and_init_igrill_model_() {
  const char *service;
  if (has_service_(IGRILL_MINI_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: IGrill mini");
    num_probes = 1;
    service = IGRILL_MINI_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(IGRILL_MINIV2_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: IGrill mini V2");
    num_probes = 1;
    service = IGRILL_MINIV2_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(IGRILLV2_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: IGrill V2");
    num_probes = 4;
    service = IGRILLV2_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(IGRILLV202_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: IGrill V202");
    num_probes = 4;
    service = IGRILLV202_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(IGRILLV3_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: IGrill V3");
    num_probes = 4;
    service = IGRILLV3_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(IDEVICES_KITCHEN_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: iDevices Kitchen");
    num_probes = 2;
    service = IDEVICES_KITCHEN_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(PULSE_1000_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: Pulse 1000");
    num_probes = 2;
    service = PULSE_1000_TEMPERATURE_SERVICE_UUID;
  } else if (has_service_(PULSE_2000_TEMPERATURE_SERVICE_UUID)) {
    ESP_LOGI(TAG, "Detected model: Pulse 2000");
    num_probes = 4;
    service = PULSE_2000_TEMPERATURE_SERVICE_UUID;
  } else {
    ESP_LOGE(TAG, "Could not identify IGrill model");
    return;
  }
  IGrill::add_temperature_probe_handles_(service);
  this->temperature_unit_handle_ = get_handle_(service, TEMPERATURE_UNIT_UUID);
  this->value_readers_[this->temperature_unit_handle_] = &IGrill::read_temperature_unit_;
}

bool IGrill::has_service_(const char *service) {
  auto *srv = this->parent()->get_service(esp32_ble_tracker::ESPBTUUID::from_raw(service));
  if (srv == nullptr) {
    ESP_LOGV(TAG, "No service found at service %s", service);
    return false;
  }
  return true;
}

void IGrill::add_temperature_probe_handles_(const char *service) {
  std::vector<const char *> probes = {PROBE1_TEMPERATURE, PROBE2_TEMPERATURE, PROBE3_TEMPERATURE, PROBE4_TEMPERATURE};
  std::vector<void (esphome::igrill::IGrill::*)(uint8_t *, uint16_t)> read_functions = {
      &IGrill::read_temperature1_, &IGrill::read_temperature2_, &IGrill::read_temperature3_,
      &IGrill::read_temperature4_};
  std::vector<const char *> thresholds = {PROBE1_THRESHOLD, PROBE2_THRESHOLD, PROBE3_THRESHOLD, PROBE4_THRESHOLD};
  std::vector<void (esphome::igrill::IGrill::*)(uint8_t *, uint16_t)> threshold_read_functions = {
      &IGrill::read_threshold1_, &IGrill::read_threshold2_, &IGrill::read_threshold3_, &IGrill::read_threshold4_};
  for (int i = 0; i < this->num_probes; i++) {
    if (this->sensors_[i])  // only add handles for configured sensors
    {
      uint16_t probe_handle = get_handle_(service, probes[i]);
      this->probe_handles_.push_back(probe_handle);
      this->value_readers_[probe_handle] = read_functions[i];
      ESP_LOGV(TAG, "Probe number %d added with handle 0x%x", i, probe_handle);
    } else {
      ESP_LOGD(TAG, "No sensor configured for probe number %d. Skipping", i + 1);
    }

    if (this->threshold_numbers_[i])  // only add handles for configured threshold numbers
    {
      uint16_t threshold_handle = get_handle_(service, thresholds[i]);
      this->threshold_handles_[i] = threshold_handle;
      this->value_readers_[threshold_handle] = threshold_read_functions[i];
      ESP_LOGV(TAG, "Threshold for probe number %d added with handle 0x%x", i, threshold_handle);
    }
  }
  if (service == PULSE_1000_TEMPERATURE_SERVICE_UUID || service == PULSE_2000_TEMPERATURE_SERVICE_UUID) {
    // Add heating element probes for the Pulse grill if any are configured
    if (pulse_heating_actual1_ || pulse_heating_actual2_ || pulse_heating_setpoint1_ || pulse_heating_setpoint2_) {
      this->pulse_element_handle_ = get_handle_(PULSE_ELEMENT_SERVICE_UUID, PULSE_ELEMENT_UUID);
      this->value_readers_[this->pulse_element_handle_] = &IGrill::read_pulse_element_;
    }
  }
}

uint16_t IGrill::get_handle_(const char *service, const char *characteristic) {
  auto *chr = this->parent()->get_characteristic(esp32_ble_tracker::ESPBTUUID::from_raw(service),
                                                 esp32_ble_tracker::ESPBTUUID::from_raw(characteristic));
  if (chr == nullptr) {
    ESP_LOGW(TAG, "No sensor characteristic found at service %s char %s", service, characteristic);
    return 0;
  }
  return chr->handle;
}

void IGrill::read_battery_(uint8_t *raw_value, uint16_t value_len) {
  this->battery_level_sensor_->publish_state((float) *raw_value);
}

void IGrill::read_propane_(uint8_t *raw_value, uint16_t value_len) {
  this->propane_level_sensor_->publish_state(((float) *raw_value * 25));
}

void IGrill::read_pulse_element_(uint8_t *raw_value, uint16_t value_len) {
  if (this->pulse_heating_actual1_) {
    std::string actual1;
    actual1.assign(reinterpret_cast<char *>(raw_value) + 1, 3);
    ESP_LOGV(TAG, "Parsed actual1 from pulse element data %s", actual1.c_str());
    this->pulse_heating_actual1_->publish_state(stoi(actual1));
  }
  if (this->pulse_heating_actual2_) {
    std::string actual2;
    actual2.assign(reinterpret_cast<char *>(raw_value) + 5, 3);
    ESP_LOGV(TAG, "Parsed actual2 from pulse element data %s", actual2.c_str());
    this->pulse_heating_actual2_->publish_state(stoi(actual2));
  }
  if (this->pulse_heating_setpoint1_) {
    std::string setpoint1;
    setpoint1.assign(reinterpret_cast<char *>(raw_value) + 9, 3);
    ESP_LOGV(TAG, "Parsed setpoint1 from pulse element data %s", setpoint1.c_str());
    this->pulse_heating_setpoint1_->publish_state(stoi(setpoint1));
  }
  if (this->pulse_heating_setpoint2_) {
    std::string setpoint2;
    setpoint2.assign(reinterpret_cast<char *>(raw_value) + 13, 3);
    ESP_LOGV(TAG, "Parsed setpoint2 from pulse element data %s", setpoint2.c_str());
    this->pulse_heating_setpoint2_->publish_state(stoi(setpoint2));
  }
}

void IGrill::read_temperature_unit_(uint8_t *raw_value, uint16_t value_len) {
  if (raw_value[0] == 0) {
    this->unit_of_measurement_ = FAHRENHEIT_UNIT_STRING;
  } else {
    this->unit_of_measurement_ = CELCIUS_UNIT_STRING;
  }
  // ESPHome 2026.x removed Sensor::set_unit_of_measurement() from the public API.
  // Unit of measurement must now be declared at compile time in the sensor schema / YAML.
  // The device-reported unit is logged here for reference only.
  // If your iGrill is set to °F, add `unit_of_measurement: "°F"` to each probe in YAML.
  ESP_LOGI(TAG, "Device reports temperature unit: %s (this unit can be changed in iGrill app)",
           this->unit_of_measurement_);
  if (this->unit_select_ != nullptr) {
    this->unit_select_->publish_state(std::string(this->unit_of_measurement_));
  }
  for (int i = 0; i < this->num_probes; i++) {
    if (this->sensors_[i]) {
      if (this->unit_of_measurement_ == this->sensors_[i]->get_unit_of_measurement_ref()) {
        ESP_LOGD(TAG, "Sensor: %s unit set in YAML: %s match device-reported unit: %s",
                 this->sensors_[i]->get_name().c_str(), this->sensors_[i]->get_unit_of_measurement_ref().c_str(),
                 this->unit_of_measurement_);
      } else {
        ESP_LOGW(TAG,
                 "Sensor: %s unit set in YAML: %s does not match device-reported unit: %s. Please update your YAML to "
                 "set the correct unit_of_measurement for this sensor or change the device unit with the iGrill app.",
                 this->sensors_[i]->get_name().c_str(), this->sensors_[i]->get_unit_of_measurement_ref().c_str(),
                 this->unit_of_measurement_);
      }
    }
  }
  request_read_values_();
}

void IGrill::read_temperature_(uint8_t *raw_value, uint16_t value_len, int probe) {
  uint16_t raw_temp = (raw_value[1] << 8) | raw_value[0];
  ESP_LOGV(TAG, "Parsing temperature from probe %d", probe);
  bool probe_unplugged = raw_temp == UNPLUGGED_PROBE_CONSTANT;
  bool publish = true;
  float temp = (float) raw_temp;
  if (probe_unplugged) {
    temp = this->unplugged_probe_value_;
    publish = send_value_when_unplugged_;
  }
  if (publish) {
    this->sensors_[probe]->publish_state(temp);
  }
}

void IGrill::read_threshold_(uint8_t *raw_value, uint16_t value_len, int probe) {
  std::string hex_bytes;
  char byte_str[4];
  for (uint16_t i = 0; i < value_len; i++) {
    snprintf(byte_str, sizeof(byte_str), "%02X ", raw_value[i]);
    hex_bytes += byte_str;
  }
  if (value_len < 4) {
    ESP_LOGW(TAG, "Threshold char for probe %d returned only %d bytes (expected 4), raw bytes: %s", probe,
             value_len, hex_bytes.c_str());
    return;
  }
  // The threshold characteristic holds two 16-bit little-endian fields:
  // bytes[0:2] = low-alarm threshold (the app always disables this, writing
  //              the UNPLUGGED_PROBE_CONSTANT sentinel), and
  // bytes[2:4] = high-alarm threshold, i.e. the actual target temperature.
  uint16_t low_raw = (raw_value[1] << 8) | raw_value[0];
  uint16_t high_raw = (raw_value[3] << 8) | raw_value[2];
  ESP_LOGD(TAG, "Parsing threshold from probe %d, raw bytes: %s (low=%d, high/target=%d)", probe, hex_bytes.c_str(),
           low_raw, high_raw);
  if (this->threshold_numbers_[probe] != nullptr) {
    if (high_raw == UNPLUGGED_PROBE_CONSTANT) {
      // No target temperature currently stored on the device for this probe
      // (never set via the app or over BLE). Publish NAN so it shows as
      // "unknown" rather than the raw sentinel value.
      this->threshold_numbers_[probe]->publish_state(NAN);
    } else {
      this->threshold_numbers_[probe]->publish_state((float) high_raw);
    }
  }
}

void IGrill::write_threshold(int probe_num, float value) {
  if (probe_num < 1 || probe_num > 4) {
    ESP_LOGW(TAG, "Invalid probe number %d for threshold write", probe_num);
    return;
  }
  uint16_t handle = this->threshold_handles_[probe_num - 1];
  if (handle == 0) {
    ESP_LOGW(TAG, "No threshold handle known for probe %d yet, is the device connected?", probe_num);
    return;
  }
  if (this->node_state != esp32_ble_tracker::ClientState::ESTABLISHED) {
    ESP_LOGW(TAG, "Not connected to iGrill, can't write threshold for probe %d", probe_num);
    return;
  }
  // Matches the official app's payload format: two 16-bit little-endian
  // fields. The low-alarm threshold is always disabled (sentinel value),
  // and the high-alarm threshold carries the actual target temperature.
  uint16_t low_raw = UNPLUGGED_PROBE_CONSTANT;
  uint16_t high_raw = (uint16_t) value;
  uint8_t payload[4] = {
      (uint8_t) (low_raw & 0xFF),
      (uint8_t) ((low_raw >> 8) & 0xFF),
      (uint8_t) (high_raw & 0xFF),
      (uint8_t) ((high_raw >> 8) & 0xFF),
  };
  ESP_LOGD(TAG, "Writing threshold %d to probe %d (handle 0x%x), payload: %02X %02X %02X %02X", high_raw, probe_num,
           handle, payload[0], payload[1], payload[2], payload[3]);
  auto status =
      esp_ble_gattc_write_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(), handle, sizeof(payload),
                               payload, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error writing threshold char at handle 0x%x, status=%d", handle, status);
  }
}

void IGrillThresholdNumber::control(float value) {
  // Optimistically reflect the new value immediately; the next poll cycle
  // will read the value back from the device and correct it if the write
  // failed for some reason (e.g. disconnected).
  this->publish_state(value);
  if (this->parent_ != nullptr) {
    this->parent_->write_threshold(this->probe_num_, value);
  } else {
    ESP_LOGW("igrill.number", "IGrillThresholdNumber has no parent IGrill set");
  }
}

void IGrillThresholdNumber::dump_config() { LOG_NUMBER("  ", "IGrill Threshold", this); }

void IGrill::write_temperature_unit(bool fahrenheit) {
  if (this->node_state != esp32_ble_tracker::ClientState::ESTABLISHED) {
    ESP_LOGW(TAG, "Not connected to iGrill, can't write the temperature unit");
    return;
  }
  uint8_t raw = fahrenheit ? 0 : 1;
  ESP_LOGD(TAG, "Writing temperature unit %s to handle 0x%x", fahrenheit ? FAHRENHEIT_UNIT_STRING : CELCIUS_UNIT_STRING,
           this->temperature_unit_handle_);
  auto status = esp_ble_gattc_write_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                         this->temperature_unit_handle_, sizeof(raw), &raw, ESP_GATT_WRITE_TYPE_RSP,
                                         ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error writing the temperature unit, status=%d", status);
  }
}

void IGrillTemperatureUnitSelect::control(const std::string &value) {
  // The state is not published here: it follows what the device reports after the write.
  if (this->parent_ == nullptr) {
    ESP_LOGW("igrill.select", "IGrillTemperatureUnitSelect has no parent IGrill set");
    return;
  }
  this->parent_->write_temperature_unit(value == FAHRENHEIT_UNIT_STRING);
}

void IGrillTemperatureUnitSelect::dump_config() { LOG_SELECT("  ", "IGrill Temperature Unit", this); }

void IGrill::update() {
  switch (this->node_state) {
    case esp32_ble_tracker::ClientState::ESTABLISHED:
      if (!this->unit_of_measurement_) {
        ESP_LOGD(TAG, "Requesting read of temperature unit");
        request_temp_unit_read_();
      } else {
        ESP_LOGD(TAG, "Requesting read of all values");
        request_read_values_();
      }
      break;

    default:
      ESP_LOGD(TAG, "No IGrill device connected");
      break;
  }
}

void IGrill::send_authentication_challenge_() {
  uint8_t zero_payload[16] = {};
  ESP_LOGD(TAG, "Sending app challenge with all '0's");
  auto status =
      esp_ble_gattc_write_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(), app_challenge_handle_,
                               sizeof(zero_payload), zero_payload, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error writing challenge to app challenge characteristic, status=%d", status);
  }
}

void IGrill::loopback_device_challenge_response_(uint8_t *raw_value, uint16_t value_len) {
  ESP_LOGD(TAG, "Sending encrypted device response back to device.");
  auto status =
      esp_ble_gattc_write_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(), device_response_handle_,
                               value_len, raw_value, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error writing challenge response to device response characteristic, status=%d", status);
  }
}

void IGrill::request_device_challenge_read_() {
  ESP_LOGV(TAG, "Requesting read of encrypted device response from device on handle (0x%x)",
           this->device_challenge_handle_);
  auto status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                        this->device_challenge_handle_, ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error sending read request for device_challenge, status=%d, handle=0x%x", status,
             this->device_challenge_handle_);
  }
}

void IGrill::request_temp_unit_read_() {
  ESP_LOGV(TAG, "Requesting read of temperature unit on handle (0x%x)", this->temperature_unit_handle_);
  auto status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                        this->temperature_unit_handle_, ESP_GATT_AUTH_REQ_NONE);
  if (status) {
    ESP_LOGW(TAG, "Error sending read request for temperature unit, status=%d, handle=0x%x", status,
             this->temperature_unit_handle_);
  }
}

void IGrill::request_read_values_() {
  esp_err_t status = ESP_OK;

  // Read battery level
  if (this->battery_level_sensor_ != nullptr) {
    ESP_LOGV(TAG, "Requesting read of battery level on handle (0x%x)", this->battery_level_handle_);
    status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                     this->battery_level_handle_, ESP_GATT_AUTH_REQ_NONE);
    if (status) {
      ESP_LOGW(TAG, "Error sending read request for sensor, status=%d, handle=0x%x", status,
               this->battery_level_handle_);
    }
  }

  // Read temperature probes
  for (auto &probe_handle : probe_handles_) {
    ESP_LOGV(TAG, "Requesting read of temperature probe on handle (0x%x)", probe_handle);
    status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(), probe_handle,
                                     ESP_GATT_AUTH_REQ_NONE);
    if (status) {
      ESP_LOGW(TAG, "Error sending read request for sensor, status=%d, handle=0x%x", status, probe_handle);
    }
  }

  // Read threshold (target/alarm) values for any configured probes
  for (int i = 0; i < this->num_probes; i++) {
    if (this->threshold_numbers_[i] != nullptr && this->threshold_handles_[i] != 0) {
      ESP_LOGV(TAG, "Requesting read of threshold on handle (0x%x)", this->threshold_handles_[i]);
      status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                       this->threshold_handles_[i], ESP_GATT_AUTH_REQ_NONE);
      if (status) {
        ESP_LOGW(TAG, "Error sending read request for threshold, status=%d, handle=0x%x", status,
                 this->threshold_handles_[i]);
      }
    }
  }

  // Read propane level
  if (this->propane_level_sensor_ != nullptr) {
    ESP_LOGV(TAG, "Requesting read of propane level on handle (0x%x)", this->propane_level_handle_);
    status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                     this->propane_level_handle_, ESP_GATT_AUTH_REQ_NONE);
    if (status) {
      ESP_LOGW(TAG, "Error sending read request for sensor, status=%d, handle=0x%x", status,
               this->propane_level_handle_);
    }
  }

  // Read pulse element
  if (pulse_heating_actual1_ || pulse_heating_actual2_ || pulse_heating_setpoint1_ || pulse_heating_setpoint2_) {
    ESP_LOGV(TAG, "Requesting read of pulse element on handle (0x%x)", this->pulse_element_handle_);
    status = esp_ble_gattc_read_char(this->parent()->get_gattc_if(), this->parent()->get_conn_id(),
                                     this->pulse_element_handle_, ESP_GATT_AUTH_REQ_NONE);
    if (status) {
      ESP_LOGW(TAG, "Error sending read request for sensor, status=%d, handle=0x%x", status,
               this->pulse_element_handle_);
    }
  }
}

bool IGrill::is_same_address_(uint8_t *a, uint8_t *b) {
  for (size_t i = 0; i < 6; i++) {
    if (a[i] != b[i]) {
      ESP_LOGV(TAG, "Addresses do not match a: %02X:%02X:%02X:%02X:%02X:%02X b: %02X:%02X:%02X:%02X:%02X:%02X", a[0],
               a[1], a[2], a[3], a[4], a[5], b[0], b[1], b[2], b[3], b[4], b[5]);
      return false;
    }
  }
  return true;
}

void IGrill::dump_config() {
  for (auto &element : this->sensors_) {
    if (element) {
      LOG_SENSOR("  ", "Temperature", element);
    }
  }
  if (this->battery_level_sensor_ != nullptr) {
    LOG_SENSOR("  ", "Battery Level", this->battery_level_sensor_);
  }
  if (this->propane_level_sensor_ != nullptr) {
    LOG_SENSOR("  ", "Propane Level", this->propane_level_sensor_);
  }
  if (this->pulse_heating_actual1_ != nullptr) {
    LOG_SENSOR("  ", "Pulse heating actual 1", this->pulse_heating_actual1_);
  }
  if (this->pulse_heating_actual2_ != nullptr) {
    LOG_SENSOR("  ", "Pulse heating actual 2", this->pulse_heating_actual2_);
  }
  if (this->pulse_heating_setpoint1_ != nullptr) {
    LOG_SENSOR("  ", "Pulse heating setpoint 1", this->pulse_heating_setpoint1_);
  }
  if (this->pulse_heating_setpoint2_ != nullptr) {
    LOG_SENSOR("  ", "Pulse heating setpoint 2", this->pulse_heating_setpoint2_);
  }
  for (auto &threshold_number : this->threshold_numbers_) {
    if (threshold_number) {
      LOG_NUMBER("  ", "Threshold", threshold_number);
    }
  }
}

IGrill::IGrill() : PollingComponent(10000) {}

}  // namespace igrill
}  // namespace esphome

#endif  // USE_ESP32
