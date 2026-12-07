#pragma once

#include "hal_st/middlewares/coprocessor/CoprocessorImageStagingWb.hpp"
#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include "hal_st/middlewares/coprocessor/WirelessCoprocessorUpgradeWb.hpp"
#include "hal_st/stm32fxxx/FlashCoordinatedWithWirelessStack.hpp"
#include "hal_st/stm32fxxx/FlashInternalStm.hpp"
#include "hal_st/stm32fxxx/WatchDogStm.hpp"
#include "infra/util/Crc.hpp"
#include "services/hil/HilCommand.hpp"
#include "services/hil/commands/HilPendingOperation.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace validation
{
    class CoprocessorCommands
        : public services::TerminalCommands
    {
    public:
        explicit CoprocessorCommands(services::HilContext& context);

        infra::MemoryRange<const Command> Commands() override;

    private:
        class CrcIntegrity
            : public hal::CoprocessorImageIntegrity
        {
        public:
            explicit CrcIntegrity(uint32_t expected);

            void Start() override;
            void Update(infra::ConstByteRange data) override;
            bool Passed() override;

        private:
            uint32_t expected;
            infra::Crc32 crc;
        };

        services::HilStatus Open(const services::HilArguments& arguments);
        services::HilStatus Info(const services::HilArguments& arguments);
        services::HilStatus Status(const services::HilArguments& arguments);
        services::HilStatus Fus(const services::HilArguments& arguments);
        services::HilStatus Layout(const services::HilArguments& arguments);
        services::HilStatus Begin(const services::HilArguments& arguments);
        services::HilStatus Write(const services::HilArguments& arguments);
        services::HilStatus End(const services::HilArguments& arguments);
        services::HilStatus Discard(const services::HilArguments& arguments);
        services::HilStatus Erase(const services::HilArguments& arguments);
        services::HilStatus Plan(const services::HilArguments& arguments);
        services::HilStatus Start(const services::HilArguments& arguments);

        services::HilStatus NeedReady() const;
        services::HilStatus NeedChangeAllowed() const;
        services::HilStatus ParsePlanOptions(const services::HilArguments& arguments, hal::PlanOptions& options) const;
        void StartTransport();
        void Construct(uint32_t journalPage);
        void Resume(hal::RunningFirmware runningFirmware);
        void Outcome(const hal::WirelessCoprocessorUpgradeWb::Outcome& outcome);
        void Complete();
        void Ended(hal::CoprocessorImageCheck check);
        void PrintPlan(services::HilResponse::Line& line, const hal::UpgradePlan& plan) const;

    private:
        services::HilContext& context;
        services::HilPendingOperation pending;
        uint32_t operation = 0;

        hal::WatchDogStm watchdog;
        std::optional<hal::FlashHomogeneousInternalStm> internalFlash;
        std::optional<hal::FlashCoordinatedWithWirelessStack> flash;
        hal::FirmwareUpgradeServicesWb firmwareUpgradeServices;
        std::optional<hal::CoprocessorImageStagingWb> staging;
        std::optional<hal::WirelessCoprocessorUpgradeWb> upgrade;
        std::optional<CrcIntegrity> integrity;

        uint32_t journalPage = 0;
        bool ready = false;
        bool powerCycleRequired = false;
        std::optional<uint32_t> uploadRemaining;
        std::array<uint8_t, 120> chunk{};

        std::array<Command, 12> commands;
    };
}
