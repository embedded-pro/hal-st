#pragma once

#include "hal/interfaces/Flash.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorImageStagingWb.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorUpgradeJournalWb.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorUpgradePlanWb.hpp"
#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include "infra/timer/Timer.hpp"
#include "infra/util/BoundedVector.hpp"
#include "infra/util/Function.hpp"
#include "infra/util/MemoryRange.hpp"
#include <chrono>
#include <cstdint>
#include <optional>

namespace hal
{
    class WirelessCoprocessorUpgradeWb
    {
    public:
        enum class Result : uint8_t
        {
            idle,
            stepDone,
            planDone,
            stepFailed,
            powerCycleRequired,
            secureAreaNotReleased
        };

        struct Outcome
        {
            Result result = Result::idle;
            uint8_t step = 0;
            UpgradeAction action = UpgradeAction::startWirelessStack;
            CoprocessorInformation information;
            FirmwareUpgradeServices::Status lastStatus{ FirmwareUpgradeServices::State::idle, 0 };
        };

        struct Region
        {
            uint32_t start = 0;
            uint32_t end = 0;
        };

        enum class Area : uint8_t
        {
            journal,
            installArea,
            staging
        };

        struct Overlap
        {
            static constexpr uint8_t otherArea = 0xff;

            Area area = Area::journal;
            uint8_t region = otherArea;
        };

        using Overlaps = infra::BoundedVector<Overlap>::WithMaxSize<8>;

        struct Timing
        {
            infra::Duration statusPollInterval = std::chrono::milliseconds(100);
            uint16_t idlePollsBeforeRetry = 300;
            infra::Duration commandTimeout = std::chrono::seconds(60);
            infra::Duration readyTimeout = std::chrono::seconds(10);
        };

        struct Config
        {
            constexpr Config()
            {}

            Timing timing;
            uint8_t maxRetries = 2;
            uint32_t firmwareUpgradeServicesStart = 0xf4000;
            uint32_t maxPairingDataSize = 0x4000;
        };

        WirelessCoprocessorUpgradeWb(hal::Flash& internalFlash, uint32_t journalSector, CoprocessorImageStagingWb& staging, FirmwareUpgradeServices& firmwareUpgradeServices,
            infra::MemoryRange<const Region> applicationRegions, const infra::Function<void(Outcome)>& onOutcome, const Config& config = Config());

        void Resume(RunningFirmware runningFirmware);

        const CoprocessorInformation& Information() const;
        Overlaps CheckLayout() const;
        UpgradePlan MakePlan(const PlanOptions& options = PlanOptions()) const;
        void Start(const UpgradePlan& plan);

    private:
        InstallLimits Limits() const;
        void AddOverlaps(Overlaps& overlaps, Area area, Region region) const;
        std::optional<Region> InstallArea() const;

        void ContinueResume();
        void Continue();
        void ContinueStep();
        void BeginStep();
        void Install(const UpgradeStep& step);
        std::optional<uint32_t> InstallAddress(const UpgradeStep& step) const;
        bool AreaFree(Region area) const;
        void Issue();
        void IssueCommand();
        void SendCommand();
        void PollUntilDone();
        void Poll();
        void Confirm();
        void Done();
        void Copy();
        void Copied();
        void StopPolling();
        FirmwareUpgradeServices::Status ReadStatus();
        bool Confirmed(const UpgradeStep& step) const;
        void Retry();
        void Fail();
        void Stop(Result result);
        void PowerCycleRequired();

        const UpgradeStep& CurrentStep() const;
        void Report(Result result, uint8_t step, UpgradeAction action);

    private:
        hal::Flash& flash;
        CoprocessorUpgradeJournalWb journal;
        CoprocessorImageStagingWb& staging;
        FirmwareUpgradeServices& firmwareUpgradeServices;
        infra::MemoryRange<const Region> applicationRegions;
        infra::Function<void(Outcome)> onOutcome;
        Config config;

        RunningFirmware runningFirmware = RunningFirmware::wirelessStack;
        CoprocessorInformation information;

        infra::TimerSingleShot readyTimer;
        infra::TimerRepeating pollTimer;
        infra::TimerSingleShot commandTimer;
        bool readingAfterReadyTimeout = false;
        bool resumePending = false;
        uint16_t idlePolls = 0;
        FirmwareUpgradeServices::Status lastStatus{ FirmwareUpgradeServices::State::idle, 0 };
        uint32_t installAddress = 0;
    };
}
