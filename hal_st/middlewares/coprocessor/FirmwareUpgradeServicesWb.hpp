#pragma once

#include <compare>
#include <cstdint>
#include <optional>

namespace hal
{
    struct CoprocessorVersion
    {
        uint8_t major = 0;
        uint8_t minor = 0;
        uint8_t sub = 0;

        auto operator<=>(const CoprocessorVersion& other) const = default;
    };

    enum class RunningFirmware : uint8_t
    {
        wirelessStack,
        firmwareUpgradeServices
    };

    struct CoprocessorInformation
    {
        RunningFirmware runningFirmware = RunningFirmware::wirelessStack;
        CoprocessorVersion firmwareUpgradeServices;
        std::optional<CoprocessorVersion> wirelessStack;
        uint8_t wirelessStackType = 0;
        uint32_t secureFlashStart = 0;
        std::optional<uint8_t> lastFirmwareUpgradeServicesState;
        bool firmwareUpgradeServicesUpgradePending = false;
    };

    class FirmwareUpgradeServices
    {
    public:
        enum class State : uint8_t
        {
            idle,
            wirelessStackUpgradeOngoing,
            firmwareUpgradeServicesUpgradeOngoing,
            serviceOngoing,
            error
        };

        struct Status
        {
            State state;
            uint8_t errorCode;
        };

        FirmwareUpgradeServices() = default;
        FirmwareUpgradeServices(const FirmwareUpgradeServices& other) = delete;
        FirmwareUpgradeServices& operator=(const FirmwareUpgradeServices& other) = delete;

        virtual CoprocessorInformation ReadInformation() const = 0;
        virtual void RequestFirmwareUpgradeServices() = 0;
        virtual Status GetStatus() = 0;
        virtual bool Upgrade() = 0;
        virtual bool DeleteWirelessStack() = 0;
        virtual bool StartWirelessStack() = 0;
        virtual void ResetDevice() = 0;

    protected:
        ~FirmwareUpgradeServices() = default;
    };

    inline std::optional<CoprocessorVersion> InstalledWirelessStack(uint32_t deviceInfoStackVersion)
    {
        if (deviceInfoStackVersion == 0 || deviceInfoStackVersion == 0xffffffff)
            return std::nullopt;

        return CoprocessorVersion{ static_cast<uint8_t>(deviceInfoStackVersion >> 24), static_cast<uint8_t>(deviceInfoStackVersion >> 16), static_cast<uint8_t>(deviceInfoStackVersion >> 8) };
    }

    class FirmwareUpgradeServicesWb
        : public FirmwareUpgradeServices
    {
    public:
        CoprocessorInformation ReadInformation() const override;
        void RequestFirmwareUpgradeServices() override;
        Status GetStatus() override;
        bool Upgrade() override;
        bool DeleteWirelessStack() override;
        bool StartWirelessStack() override;
        void ResetDevice() override;
    };
}
