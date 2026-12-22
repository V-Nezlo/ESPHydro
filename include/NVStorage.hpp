/*!
@file
@brief Класс для хранения NV данных
@author V-Nezlo (vlladimirka@gmail.com)
@date 09.04.2024
@version 1.0
*/

#ifndef INCLUDE_NVSTORAGE_HPP_
#define INCLUDE_NVSTORAGE_HPP_

#include "MasterMonitor.hpp"
#include "Types.hpp"
#include <esp_log.h>
#include <nvs_flash.h>
#include <nvs.h>

class NVStorage {
	static constexpr char kSettingsNamespaceName[] = "Settings";
	static constexpr char kSettingsKeyName[] = "Common";

public:
	static bool init()
	{
		return init_impl();
	}

	static bool writeSettings(const Settings *aSettings)
	{
		return writeBlob(kSettingsNamespaceName, kSettingsKeyName, aSettings, sizeof(Settings));
	}

	static bool readSettings(Settings *aSettings)
	{
		size_t size = sizeof(Settings);
		if (!readBlob(kSettingsNamespaceName, kSettingsKeyName, aSettings, &size) || size != sizeof(Settings))
			return false;

		return validSettings(*aSettings);
	}

private:
	static bool validSettings(const Settings &s)
	{
		// Проверяем представление bool до чтения самих значений из NVS.
		const auto validFlag = [](const bool *flag) {
			return *reinterpret_cast<const unsigned char *>(flag) <= 1;
		};
		const auto validTime = [](uint8_t hour, uint8_t min) {
			return hour < 24 && min < 60;
		};

		return validFlag(&s.pump.enabled) && validFlag(&s.lamp.enabled) &&
			validFlag(&s.common.tapSoundEnabled) && validFlag(&s.common.alarmSoundEnabled) &&
			validFlag(&s.common.loggingEnabled) && validFlag(&s.modules.phSensor) &&
			validFlag(&s.modules.ppmSensor) && validFlag(&s.modules.busRecovery) &&
			validFlag(&s.silentMode.enabled) &&
			s.pump.mode <= PumpModes::EBBDam && s.pump.onTime && s.pump.offTime &&
			s.pump.swingTime <= 10 && s.common.displayBrightness >= 30 && s.common.buzzerVolume <= 100 &&
			validTime(s.lamp.lampOnHour, s.lamp.lampOnMin) && validTime(s.lamp.lampOffHour, s.lamp.lampOffMin) &&
			validTime(s.silentMode.startHour, s.silentMode.startMin) && validTime(s.silentMode.endHour, s.silentMode.endMin);
	}

	static bool init_impl() 
	{
		esp_err_t err = nvs_flash_init();
		if (err == ESP_OK) {
			ESP_LOGI("NVS", "NVS partition initilized");
			return true;
		} else {
			ESP_LOGE("NVS", "NVS partition initialization error: %d (%s)", err, esp_err_to_name(err));
			MasterMonitor::instance().setFlag(MasterFlags::InternalMemError);

			return false;
		};
	}

	static bool openNamespace(const char* name_group, nvs_open_mode_t open_mode, nvs_handle_t *nvs_handle)
	{
		esp_err_t err = nvs_open(name_group, open_mode, nvs_handle); 
		if (err != ESP_OK) {
			if (!((err == ESP_ERR_NVS_NOT_FOUND) && (open_mode == NVS_READONLY))) {
			ESP_LOGE("NVS", "Error opening NVS namespace \"%s\": %d (%s)!", name_group, err, esp_err_to_name(err));
			};
			return false;
		};
		return true;
	}

	static bool readBlob(const char* name_group, const char* key, void *aData, size_t *aDataSize)
	{
		nvs_handle_t handle;
		esp_err_t err;
		if (openNamespace(name_group, NVS_READONLY, &handle)) {
			err = nvs_get_blob(handle, key, aData, aDataSize);
			nvs_close(handle);

			if (err == ESP_OK) {
				ESP_LOGI("NVS", "NVS read successful");
				return true;
			} else {
				ESP_LOGE("NVS", "NVS read error: %d (%s)", err, esp_err_to_name(err));
				return false;
			};

		} else {
			return false;
		}
	}

	static bool writeBlob(const char* name_group, const char* key, const void *aData, size_t aDataSize)
	{
		nvs_handle_t handle;
		esp_err_t err;
		if (openNamespace(name_group, NVS_READWRITE, &handle)) {
			err = nvs_set_blob(handle, key, aData, aDataSize);
			if (err == ESP_OK)
				err = nvs_commit(handle);
			nvs_close(handle);
			
			if (err == ESP_OK) {
				ESP_LOGI("NVS", "NVS write successful");
				return true;
			} else {
				ESP_LOGE("NVS", "NVS write error: %d (%s)", err, esp_err_to_name(err));
				return false;
			};

		} else {
			return false;
		}
	}
};

#endif // INCLUDE_NVSTORAGE_HPP_
