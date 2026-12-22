/*!
@file
@brief ООП обертка для драйвера RTC DS3231
@author V-Nezlo (vlladimirka@gmail.com)
@date 18.04.2024
@version 1.0
*/

#include "MasterMonitor.hpp"
#include "DS3231.hpp"

#ifndef AUTO_YEAR
  #define AUTO_YEAR "2025"
  #define AUTO_MONTH "7"
  #define AUTO_MDAY "3"
  #define AUTO_WDAY "2"

  #define AUTO_HOUR "10"
  #define AUTO_MIN "11"
  #define AUTO_SEC "12"
#endif

DS3231::DS3231(uint8_t aPort, uint8_t aSdaPin, uint8_t aSclPin) : 
	dev{}, 
	lastReadTime{0},
	present{false}
{
	// Уберем мусор из структуры без конструктора
	memset(&dev, 0, sizeof(i2c_dev_t));
	// Функция только создает дескриптор, обращений внутри никаких нет
	ESP_ERROR_CHECK(ds3231_init_desc(&dev, static_cast<i2c_port_t>(aPort), static_cast<gpio_num_t>(aSdaPin),
		static_cast<gpio_num_t>(aSclPin)));

	const auto result = probe();
	if (result == ESP_OK) {
		present = true;

		ESP_LOGI("RTC", "RTC Initialized");

		if (!isConfigured()) {
			initialConfigure();
		}
	} else {
		ESP_LOGE("RTC", "DS3231 init failed, %i", static_cast<int>(result));
		MasterMonitor::instance().setFlag(MasterFlags::RTCError);

		// Уничтожим дескриптор за ненужностью
		ESP_ERROR_CHECK(ds3231_free_desc(&dev));
	}
}

esp_err_t DS3231::probe()
{
	ds3231_alarm_t alarmFlags;
	return ds3231_get_alarm_flags(&dev, &alarmFlags);
}

void DS3231::process(std::chrono::milliseconds aCurrentTime)
{
	if (present && (aCurrentTime > lastReadTime + std::chrono::milliseconds{250})) {
		lastReadTime = aCurrentTime;

		auto result = getCurrentTime();
		if (result.second) {
			Event ev;
			ev.type = EventType::GetCurrentTime;
			ev.data.time.hour = result.first.hour;
			ev.data.time.minutes = result.first.minutes;
			ev.data.time.seconds = result.first.seconds;
			EventBus::throwEvent(&ev, this);
		}
	}
}

bool DS3231::setCurrentTime(Time aTime)
{
	tm time{};
	if (ds3231_get_time(&dev, &time) != ESP_OK)
		return false;

	// Забираем все данные, обновляем только часы минуты секунды
	time.tm_hour = aTime.hour;
	time.tm_min = aTime.minutes;
	time.tm_sec = aTime.seconds;

	const auto result = ds3231_set_time(&dev, &time);

	if (result == ESP_OK) {
		return true;
	} else {
		return false;
	}
}

std::pair<Time, bool> DS3231::getCurrentTime()
{
	tm time;
	Time newTime{0,0,0};
	bool valid{false};

	const auto result = ds3231_get_time(&dev, &time);

	if (result == ESP_OK) {
		newTime.hour = time.tm_hour;
		newTime.minutes = time.tm_min;
		newTime.seconds = time.tm_sec;
		valid = true;
	}

	return std::make_pair(newTime, valid);
}

EventResult DS3231::handleEvent(Event *e)
{
	switch(e->type) {
		case EventType::SetCurrentTime:
			if (present) {
				setCurrentTime(e->data.time);
			}
			return EventResult::HANDLED;
			break;
		default:
			return EventResult::IGNORED;
			break;
	}
}

/// @brief Проверим настройку времени по установленному году
bool DS3231::isConfigured()
{
	tm time{};
	if (ds3231_get_time(&dev, &time) != ESP_OK) {
		MasterMonitor::instance().setFlag(MasterFlags::RTCError);
		return true; // При ошибке чтения не перезаписываем часы.
	}

	if (time.tm_year + 1900 >= atoi(AUTO_YEAR)) {
		return true;
	} else {
		return false;
	}
}

bool DS3231::initialConfigure()
{
	tm time;
	time.tm_year = atoi(AUTO_YEAR) - 1900;
	time.tm_mon = atoi(AUTO_MONTH) - 1;
	time.tm_mday = atoi(AUTO_MDAY);
	time.tm_wday = atoi(AUTO_WDAY) - 1;

	time.tm_hour = atoi(AUTO_HOUR);
	time.tm_min = atoi(AUTO_MIN);
	time.tm_sec = atoi(AUTO_SEC);

	const auto result = ds3231_set_time(&dev, &time);

	if (result == ESP_OK) {
		return true;
	} else {
		return false;
	}
}
