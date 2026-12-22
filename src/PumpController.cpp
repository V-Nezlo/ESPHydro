/*!
@file
@brief Обработчик насоса
@author V-Nezlo (vlladimirka@gmail.com)
@date 09.04.2024
@version 1.0
*/

#include "MutexLock.hpp"
#include "PumpController.hpp"
#include "Options.hpp"
#include "UpperMonitor.hpp"
#include "LowerMonitor.hpp"
#include "MasterMonitor.hpp"
#include "freertos/semphr.h"

PumpController::PumpController() :
	mode{PumpModes::EBBNormal},
	workingState{PlainType::Drainage},
	actualPumpState{PumpState::PumpOff},
	damTankState{DamTankState::DamUnlocked},
	currentWaterLevel{0},
	upperState{false},
	swingState{SwingState::SwingOff},
	desiredPumpState{PumpState::PumpOff},
	lastActionTime{0},
	lastSwingTime{0},
	waterFillingTimer{0},
	lastChecksTime{0},
	lastValidatorTime{0},
	fillingCheckEn{false},
	enabled{false},
	pumpOnTime{0},
	pumpOffTime{0},
	swingTime{0},
	maxFloodingTime{0},
	mutex{xSemaphoreCreateMutex()}
{
}

EventResult PumpController::handleEvent(Event *e)
{
	switch(e->type) {
		case EventType::SettingsUpdated: {
			// Чтобы обеспечить нормальный переход между режимами - замутексуем
			MutexLock lock(mutex);
			enabled = e->data.settings.pump.enabled;
			pumpOnTime = std::chrono::seconds(e->data.settings.pump.onTime);
			pumpOffTime = std::chrono::seconds(e->data.settings.pump.offTime);
			swingTime = std::chrono::seconds(e->data.settings.pump.swingTime);
			maxFloodingTime = std::chrono::seconds{e->data.settings.pump.maxFloodingTime};
			updateMode(e->data.settings.pump.mode);
			} return EventResult::PASS_ON;
		case EventType::UpdateLowerData: {
			MutexLock lock(mutex);
			currentWaterLevel = e->data.lowerData.waterLevel;
			actualPumpState = e->data.lowerData.pumpState ? PumpState::PumpOn : PumpState::PumpOff;
			} return EventResult::PASS_ON;
		case EventType::UpdateUpperData: {
			MutexLock lock(mutex);
			upperState = e->data.upperData.swingLevelState;
			damTankState = e->data.upperData.damState ? DamTankState::DamLocked : DamTankState::DamUnlocked;
			} return EventResult::PASS_ON;
		default:
			return EventResult::IGNORED;
	}

	return EventResult::IGNORED;
}

void PumpController::process(std::chrono::milliseconds aCurrentTime)
{
	// Используем мутекс как гарантию что переходы будут корректными
	MutexLock lock(mutex);

	// Если система не готова - скип
	if (!MasterMonitor::instance().hasFlag(MasterFlags::SystemInitialized)) {
		return;
	}

	// Если насос отключен в настройках - скип
	if (!enabled) {
		if (desiredPumpState == PumpState::PumpOn) {
			setPumpState(PumpState::PumpOff);
			setDamState(DamTankState::DamUnlocked);
		}

		return;
	}

	// Основной обработчик
	switch(mode) {
		case PumpModes::EBBNormal:
			processEBBNormalMode(aCurrentTime);
			break;
		case PumpModes::EBBSwing:
			processEBBSwingMode(aCurrentTime);
			break;
		case PumpModes::Dripping:
			processDripMode(aCurrentTime);
			break;
		case PumpModes::Maintance:
			processMaintanceMode();
			break;
		case PumpModes::EBBDam:
			processEBBDumMode(aCurrentTime);
			break;
		default:
			break;
	}

	// Если мы вошли в Drainage по причине ошибки - попытаемся сбросить ошибку до перехода в Irrigation
	if (workingState == PlainType::Drainage && permitForAction() && MasterMonitor::instance().hasFlag(MasterFlags::PumpNotOperate)) {
		MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
	}

	// Валидация состояния насоса
	if (mode != PumpModes::Maintance) {
		if (aCurrentTime > lastValidatorTime + Options::kPumpValidationTime) {
			lastValidatorTime = aCurrentTime;

			if (actualPumpState != desiredPumpState) {
				setPumpState(desiredPumpState);
			}
		}
	}
}

void PumpController::updateMode(PumpModes aNewMode)
{
	auto currentTime = TimeWrapper::milliseconds();
	lastActionTime = currentTime;
	lastSwingTime = currentTime;
	waterFillingTimer = std::chrono::milliseconds{0};
	workingState = PlainType::Drainage;
	fillingCheckEn = false;

	mode = aNewMode;
	setPumpState(PumpState::PumpOff);
	setDamState(DamTankState::DamUnlocked);

	if (aNewMode == PumpModes::Maintance) {
		MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
		MasterMonitor::instance().clearFlag(MasterFlags::DeviceMismatch);
	}
}

void PumpController::setPumpState(PumpState aState)
{
	desiredPumpState = aState;

	if (aState == PumpState::PumpOff) {
		sendCommandToPump(false);
	} else {
		sendCommandToPump(true);
	}
}

void PumpController::setDamState(DamTankState aState)
{
	if (aState == DamTankState::DamLocked) {
		sendCommandToDam(false);
	} else {
		sendCommandToDam(true);
	}
}

void PumpController::sendCommandToPump(bool aNewPumpState)
{
	Event ev;
	ev.type = EventType::ActionRequest;
	ev.data.action = aNewPumpState ? Action::TurnPumpOn : Action::TurnPumpOff;
	EventBus::throwEvent(&ev, this);
}

void PumpController::sendCommandToDam(bool aNewDamState)
{
	Event ev;
	ev.type = EventType::ActionRequest;
	ev.data.action = aNewDamState ? Action::OpenDam : Action::CloseDam;
	EventBus::throwEvent(&ev, this);
}

bool PumpController::permitForAction() const
{
	const bool pumpReady = LowerMonitor::instance().isPresent();
	const bool upperReady = UpperMonitor::instance().isPresent();
	const bool systemReady = MasterMonitor::instance().hasFlag(MasterFlags::SystemInitialized);
	const bool waterReady = currentWaterLevel > Options::kMinWaterLevelForWork;

	switch (mode) {
		case PumpModes::EBBNormal:
			return pumpReady && systemReady && waterReady;
			break;

		case PumpModes::EBBSwing:
			return pumpReady && upperReady && systemReady && waterReady;
			break;

		case PumpModes::Maintance:
			return true;

		case PumpModes::Dripping:
			return pumpReady && waterReady;

		default:
			return false;
	}

}

/// @brief EBB режим, вкл выкл насоса по времени
void PumpController::processEBBNormalMode(std::chrono::milliseconds aCurrentTime)
{
	switch (workingState) {
		case PlainType::Irrigation:
		// Если насос сейчас включен - смотрим, не пора ли выключать
			if (aCurrentTime > lastActionTime + pumpOnTime) {
				lastActionTime = aCurrentTime;
				setPumpState(PumpState::PumpOff);
				workingState = PlainType::Drainage;
			}
			break;
		case PlainType::Drainage:
			if (aCurrentTime > lastActionTime + pumpOffTime) {
				lastActionTime = aCurrentTime;
				if (permitForAction()) {
					setPumpState(PumpState::PumpOn);
					workingState = PlainType::Irrigation;
					MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
				} else {
					MasterMonitor::instance().setFlag(MasterFlags::PumpNotOperate);
				}
			}
			break;
	}
}

/// @brief Расширенный EBB режим, вкл выкл насоса по времени и отработка "качелей"
void PumpController::processEBBSwingMode(std::chrono::milliseconds aCurrentTime)
{
	if (aCurrentTime > lastChecksTime + std::chrono::milliseconds{200}) {
		lastChecksTime = aCurrentTime;

		switch (workingState) {
			case PlainType::Irrigation:
				// Если насос сейчас включен - смотрим, не пора ли выключать
				if (aCurrentTime > lastActionTime + pumpOnTime) {
					lastActionTime = aCurrentTime;
					setPumpState(PumpState::PumpOff);
					workingState = PlainType::Drainage;
					fillingCheckEn = false;
				} else {
					// Проверим состояние водички во время состояния ирригации
					if (!permitForAction()) {
						setPumpState(PumpState::PumpOff);
						workingState = PlainType::Drainage;
						MasterMonitor::instance().setFlag(MasterFlags::PumpNotOperate);
						return;
					} else if (fillingCheckEn && aCurrentTime > waterFillingTimer) {
						setPumpState(PumpState::PumpOff);
						workingState = PlainType::Drainage;
						MasterMonitor::instance().setFlag(MasterFlags::TankNotFloodedInTime);
						fillingCheckEn = false;
						return;
					}

					// Обработка свинга
					if (swingState == SwingState::SwingOff && aCurrentTime > lastSwingTime + swingTime) {
						setPumpState(PumpState::PumpOn);
						swingState = SwingState::SwingOn;
					} else if (swingState == SwingState::SwingOn && upperState == true) {
						setPumpState(PumpState::PumpOff);
						swingState = SwingState::SwingOff;
						lastSwingTime = aCurrentTime;
						MasterMonitor::instance().clearFlag(MasterFlags::TankNotFloodedInTime);
						fillingCheckEn = false;
					}
				}
				break;

			case PlainType::Drainage:
				if (aCurrentTime > lastActionTime + pumpOffTime) {
					lastActionTime = aCurrentTime;
					if (permitForAction()) {
						setPumpState(PumpState::PumpOn);
						workingState = PlainType::Irrigation;
						MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
						swingState = SwingState::SwingOn;

						// Проверим время заполнения бака один раз после осушения
						waterFillingTimer = aCurrentTime + maxFloodingTime;
						fillingCheckEn = true;
					} else {
						MasterMonitor::instance().setFlag(MasterFlags::PumpNotOperate);
					}
				}
				break;
			}
	}
}

/// @brief Самый простой режим, просто вкл-выкл насоса по времени
void PumpController::processDripMode(std::chrono::milliseconds aCurrentTime)
{
	switch (workingState) {
		case PlainType::Irrigation:
		// Если насос сейчас включен - смотрим, не пора ли выключать
			if (aCurrentTime > lastActionTime + pumpOnTime) {
				lastActionTime = aCurrentTime;
				setPumpState(PumpState::PumpOff);
				workingState = PlainType::Drainage;
			}
			break;
		case PlainType::Drainage:
			if (aCurrentTime > lastActionTime + pumpOffTime) {
				lastActionTime = aCurrentTime;
				if (permitForAction()) {
					setPumpState(PumpState::PumpOn);
					workingState = PlainType::Irrigation;
					MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
				} else {
					MasterMonitor::instance().setFlag(MasterFlags::PumpNotOperate);
				}
			}
			break;
	}
}

void PumpController::processMaintanceMode()
{
	return;
}

void PumpController::processEBBDumMode(std::chrono::milliseconds aCurrentTime)
{
	switch (workingState) {
		case PlainType::Irrigation:
		// Если насос сейчас включен - смотрим, не пора ли выключать
			if (aCurrentTime > lastActionTime + pumpOnTime) {
				lastActionTime = aCurrentTime;
				setDamState(DamTankState::DamUnlocked); // Открываем дамбу при выключении
				setPumpState(PumpState::PumpOff);
				workingState = PlainType::Drainage;
			} else {
				if (upperState) { // При срабатывании поплавкового датчика закрываем дамбу и выключаем насос
					setPumpState(PumpState::PumpOff);
					setDamState(DamTankState::DamLocked);
				} else if (aCurrentTime > waterFillingTimer) {
					setPumpState(PumpState::PumpOff);
					setDamState(DamTankState::DamUnlocked);
				}
			}
			break;
		case PlainType::Drainage:
			if (aCurrentTime > lastActionTime + pumpOffTime) {
				lastActionTime = aCurrentTime;
				waterFillingTimer = aCurrentTime + maxFloodingTime;
				if (permitForAction()) {
					setPumpState(PumpState::PumpOn);
					workingState = PlainType::Irrigation;
					MasterMonitor::instance().clearFlag(MasterFlags::PumpNotOperate);
				} else {
					MasterMonitor::instance().setFlag(MasterFlags::PumpNotOperate);
				}
			}
			break;
	}
}
