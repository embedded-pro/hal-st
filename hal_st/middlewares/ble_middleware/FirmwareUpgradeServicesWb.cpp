#include "hal_st/middlewares/ble_middleware/FirmwareUpgradeServicesWb.hpp"
#include "mbox_def.h"
#include "shci.h"
#include "stm32wbxx_ll_system.h"
#include DEVICE_HEADER

namespace hal
{
    namespace
    {
        constexpr uint8_t noStack = INFO_STACK_TYPE_NONE;
        constexpr uint8_t erasedStackType = 0xff;
        constexpr uint32_t erasedVersion = 0xffffffff;

        FirmwareUpgradeServices::State ToState(uint8_t value)
        {
            if (value == FUS_STATE_VALUE_IDLE)
                return FirmwareUpgradeServices::State::idle;
            if (value >= FUS_STATE_VALUE_FW_UPGRD_ONGOING && value <= FUS_STATE_VALUE_FW_UPGRD_ONGOING_END)
                return FirmwareUpgradeServices::State::wirelessStackUpgradeOngoing;
            if (value >= FUS_STATE_VALUE_FUS_UPGRD_ONGOING && value <= FUS_STATE_VALUE_FUS_UPGRD_ONGOING_END)
                return FirmwareUpgradeServices::State::firmwareUpgradeServicesUpgradeOngoing;
            if (value >= FUS_STATE_VALUE_SERVICE_ONGOING && value <= FUS_STATE_VALUE_SERVICE_ONGOING_END)
                return FirmwareUpgradeServices::State::serviceOngoing;

            return FirmwareUpgradeServices::State::error;
        }

        CoprocessorVersion ToVersion(uint32_t word)
        {
            return { static_cast<uint8_t>(word >> INFO_VERSION_MAJOR_OFFSET), static_cast<uint8_t>(word >> INFO_VERSION_MINOR_OFFSET), static_cast<uint8_t>(word >> INFO_VERSION_SUB_OFFSET) };
        }

        const MB_FUS_DeviceInfoTable_t& FusDeviceInfoTable()
        {
            // The reference table address is the IPCC buffer address in words from the start of SRAM2A
            auto referenceTable = SRAM2A_BASE + (LL_FLASH_GetIPCCBufferAddr() << 2);
            return *reinterpret_cast<const MB_FUS_DeviceInfoTable_t*>(*reinterpret_cast<const uint32_t*>(referenceTable));
        }

        uint32_t SecureFlashStart()
        {
            FLASH_OBProgramInitTypeDef optionBytes{};
            HAL_FLASHEx_OBGetConfig(&optionBytes);
            return optionBytes.SecureFlashStartAddr - FLASH_BASE;
        }

        void ReadWhileFirmwareUpgradeServicesRun(const MB_FUS_DeviceInfoTable_t& table, CoprocessorInformation& information)
        {
            auto stackType = static_cast<uint8_t>(table.WirelessFirmwareBleInfo & INFO_STACK_TYPE_MASK);

            information.runningFirmware = RunningFirmware::firmwareUpgradeServices;
            information.firmwareUpgradeServices = ToVersion(table.FusVersion);
            information.wirelessStackType = stackType;
            information.lastFirmwareUpgradeServicesState = table.LastFusActiveState;
            information.firmwareUpgradeServicesUpgradePending = ToState(table.LastFusActiveState) == FirmwareUpgradeServices::State::firmwareUpgradeServicesUpgradeOngoing;

            if (stackType != noStack && stackType != erasedStackType && table.WirelessStackVersion != 0 && table.WirelessStackVersion != erasedVersion)
                information.wirelessStack = ToVersion(table.WirelessStackVersion);
        }

        void ReadWhileWirelessStackRuns(CoprocessorInformation& information)
        {
            WirelessFwInfo_t wirelessInfo{};
            SHCI_GetWirelessFwInfo(&wirelessInfo);

            information.runningFirmware = RunningFirmware::wirelessStack;
            information.firmwareUpgradeServices = { wirelessInfo.FusVersionMajor, wirelessInfo.FusVersionMinor, wirelessInfo.FusVersionSub };
            information.wirelessStack = CoprocessorVersion{ wirelessInfo.VersionMajor, wirelessInfo.VersionMinor, wirelessInfo.VersionSub };
            information.wirelessStackType = wirelessInfo.StackType;
        }
    }

    CoprocessorInformation FirmwareUpgradeServicesWb::ReadInformation() const
    {
        CoprocessorInformation information;
        const auto& table = FusDeviceInfoTable();

        if (table.DeviceInfoTableState == FUS_DEVICE_INFO_TABLE_VALIDITY_KEYWORD)
            ReadWhileFirmwareUpgradeServicesRun(table, information);
        else
            ReadWhileWirelessStackRuns(information);

        information.secureFlashStart = SecureFlashStart();
        return information;
    }

    void FirmwareUpgradeServicesWb::RequestFirmwareUpgradeServices()
    {
        SHCI_C2_FUS_GetState(nullptr);
        SHCI_C2_FUS_GetState(nullptr);
    }

    FirmwareUpgradeServices::Status FirmwareUpgradeServicesWb::GetStatus()
    {
        SHCI_FUS_GetState_ErrorCode_t errorCode = FUS_STATE_ERROR_NO_ERROR;
        auto state = ToState(SHCI_C2_FUS_GetState(&errorCode));

        return { state, state == State::error ? static_cast<uint8_t>(errorCode) : static_cast<uint8_t>(FUS_STATE_ERROR_NO_ERROR) };
    }

    bool FirmwareUpgradeServicesWb::Upgrade()
    {
        return SHCI_C2_FUS_FwUpgrade(0, 0) == SHCI_Success;
    }

    bool FirmwareUpgradeServicesWb::DeleteWirelessStack()
    {
        return SHCI_C2_FUS_FwDelete() == SHCI_Success;
    }

    bool FirmwareUpgradeServicesWb::StartWirelessStack()
    {
        return SHCI_C2_FUS_StartWs() == SHCI_Success;
    }

    void FirmwareUpgradeServicesWb::ResetDevice()
    {
        HAL_NVIC_SystemReset();
    }
}
