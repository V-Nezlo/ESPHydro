#include "ConfigStorage.hpp"
#include "CLI.hpp"
#include "DS3231.hpp"
#include "Display.hpp"
#include "Gpio.hpp"
#include "HydroRS.hpp"
#include "I2CGpio.hpp"
#include "LightController.hpp"
#include "LedController.hpp"
#include "MutexLock.hpp"
#include "PCF8574.hpp"
#include "PumpController.hpp"
#include "SerialWrapper.hpp"
#include "ToneBuzzer.hpp"
#include "UI.hpp"

#include <UtilitaryRS/Crc8.hpp>
#include <LovyanGFX.hpp>
#include <lvgl.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_pthread.h>
#include <esp_task_wdt.h>

#include <functional>
#include <thread>

void displayTaskFunc(void *pvParameters)
{
	auto &mutex = *static_cast<SemaphoreHandle_t *>(pvParameters);
	const TickType_t delay = std::max<TickType_t>(1, pdMS_TO_TICKS(5));
	ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

	while(true) {
		{
			MutexLock lock(mutex);
			lv_timer_handler();
			lv_tick_inc(delay * portTICK_PERIOD_MS);
		}

		esp_task_wdt_reset();
		vTaskDelay(delay);
	}
}

void initTaskFunc(void *pvParameters)
{
	vTaskDelay(pdMS_TO_TICKS(2000));

	Event ev;
	ev.type = EventType::ToneBuzzerSignal;
	ev.data.buzToneSignal = ToneBuzzerSignal::Enabling;
	EventBus::throwEvent(&ev, nullptr);

	{
		MutexLock lock(*static_cast<SemaphoreHandle_t *>(pvParameters));
		displayMainPage();
	}

	vTaskDelay(pdMS_TO_TICKS(10000));
	MasterMonitor::instance().setFlag(MasterFlags::SystemInitialized);
	vTaskDelete(NULL);
}

void recoveryTaskFunc(void *pvParameters)
{
	auto &recovery = *static_cast<Gpio *>(pvParameters);

	while(true) {
		if (MasterMonitor::instance().hasFlag(MasterFlags::BusNeedRecovery)) {
			ESP_LOGE("RS", "Bus recovery started");

			recovery.reset();
			vTaskDelay(pdMS_TO_TICKS(5000));
			recovery.set();

			vTaskDelay(pdMS_TO_TICKS(10000));

			// Рестарт всей системы
			esp_restart();
		}

		vTaskDelay(pdMS_TO_TICKS(5000));
	}
}

extern "C"
void app_main()
{
	esp_task_wdt_config_t tWdtConfig {3000, 0, true};
	ESP_ERROR_CHECK(esp_task_wdt_reconfigure(&tWdtConfig));
	ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

	ESP_ERROR_CHECK(EventBus::init() ? ESP_OK : ESP_ERR_NO_MEM);

	ConfigStorage paramStorage;
	DisplayDriver displayDriver;

	UiEventObserver uiObserver;
	SemaphoreHandle_t lvglMutex = xSemaphoreCreateMutex();
	ESP_ERROR_CHECK(lvglMutex ? ESP_OK : ESP_ERR_NO_MEM);
	uiObserver.registerLVGLMutex(&lvglMutex);

	Gpio rsLatch(Hardware::SerialRS::kLatchPin, GPIO_MODE_OUTPUT);
	SerialWrapper serial(Hardware::SerialRS::kUsartPort, 148, 148, Hardware::SerialRS::aTxPin, Hardware::SerialRS::aRxPin, rsLatch);
	HydroRS<SerialWrapper, Crc8, 64> smartBus(serial, DeviceType::Master);
	Gpio busRecoveryPin(Hardware::SerialRS::kRecoveryPin, GPIO_MODE_OUTPUT, true);

	DS3231 rtc(Hardware::RTCI2C::kI2CPort, Hardware::RTCI2C::kSdaPin, Hardware::RTCI2C::kSclPin);
	PCF8574 pcf(0x20, Hardware ::RTCI2C::kI2CPort, Hardware::RTCI2C::kSdaPin, Hardware::RTCI2C::kSclPin);

	I2CGpio greenLed{pcf, Hardware::I2CLeds::kGreenPin};
	I2CGpio blueLed{pcf, Hardware::I2CLeds::kBluePin};
	I2CGpio redLed{pcf, Hardware::I2CLeds::kRedPin};

	PumpController pumpController;
	LightController lightController;
	ToneBuzzer buzzController{Hardware::Buzzer::kPwmPin, Hardware::Buzzer::kPwmChannel};

	LedController ledController{&greenLed, &blueLed, &redLed, false};
	Cli cli;

	EventBus::registerObserver(&paramStorage);
	EventBus::registerObserver(&displayDriver);
	EventBus::registerObserver(&uiObserver);
	EventBus::registerObserver(&smartBus);
	EventBus::registerObserver(&rtc);
	EventBus::registerObserver(&pumpController);
	EventBus::registerObserver(&lightController);
	EventBus::registerObserver(&buzzController);
	EventBus::registerObserver(&ledController);
	EventBus::registerObserver(&cli);
	EventBus::registerObserver(&LowerMonitor::instance());
	EventBus::registerObserver(&UpperMonitor::instance());
	EventBus::registerObserver(&MasterMonitor::instance());

	LinearSched sched;
	sched.registerTask(&rtc);
	sched.registerTask(&pumpController);
	sched.registerTask(&lightController);
	sched.registerTask(&buzzController);
	sched.registerTask(&smartBus);
	sched.registerTask(&ledController);
	sched.registerTask(&pcf);

	// Научим все девайс мониторы пиликать при ошибках
	sched.registerTask(&MasterMonitor::instance());
	sched.registerTask(&LowerMonitor::instance());
	sched.registerTask(&UpperMonitor::instance());

	// Включаем и отрисовываем экран
	displayDriver.setupDisplay();
	displayDriver.setupLvgl();
	uiInit(&uiObserver);

	// Включаем CLI
	Cli::init();

	// Загружаем параметры во все модули
	ESP_ERROR_CHECK(paramStorage.firstLoad() ? ESP_OK : ESP_FAIL);

	// Поток для работы с дисплеем, увеличенный стек, припиненно к ядру
	ESP_ERROR_CHECK(xTaskCreatePinnedToCore(displayTaskFunc, "Display", 8 * 1024, &lvglMutex, 5, nullptr, 1) == pdPASS
		? ESP_OK : ESP_ERR_NO_MEM);

	// Таска чтобы делать какие либо init штуки
	ESP_ERROR_CHECK(xTaskCreatePinnedToCore(initTaskFunc, "Init", 4 * 1024, &lvglMutex, 5, nullptr, 0) == pdPASS
		? ESP_OK : ESP_ERR_NO_MEM);

	// Таска которая перезагрузит шину если одно из устройств ушло в загрузчик
	// Проявляется крайне редко, но может сломать работу системы
	// Перезагружать БУ нет смысла
	if (smartBus.isRecoveryEnabled()) {
		ESP_ERROR_CHECK(xTaskCreatePinnedToCore(recoveryTaskFunc, "Recovery", 2 * 1024, &busRecoveryPin, 5, nullptr, 0) == pdPASS
			? ESP_OK : ESP_ERR_NO_MEM);
	}

	MasterMonitor::instance().invoke();

	cli.start();

	while(true) {
		// Обработка SmartBus
		uint8_t buffer[64];
		const size_t len = serial.read(buffer, sizeof(buffer));
		if (len) {
			smartBus.update(buffer, len);
		}

		esp_task_wdt_reset();
		sched.doTasks();
		lgfx::delay(5);
	}
}
