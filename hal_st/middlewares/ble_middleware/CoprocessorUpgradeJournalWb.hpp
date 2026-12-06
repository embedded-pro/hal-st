#pragma once

#include "hal/interfaces/Flash.hpp"
#include "hal_st/middlewares/ble_middleware/CoprocessorUpgradePlanWb.hpp"
#include "infra/util/AutoResetFunction.hpp"
#include "infra/util/Function.hpp"
#include <array>
#include <cstdint>

namespace hal
{
    // Append-only: internal flash programs each doubleword once between erases, so each record is one doubleword
    class CoprocessorUpgradeJournalWb
    {
    public:
        enum class Mark : uint8_t
        {
            none,
            copying,
            copied,
            servicesRequested,
            resetForFirstCommand,
            issued,
            retry,
            done
        };

        CoprocessorUpgradeJournalWb(hal::Flash& flash, uint32_t sector);

        void Read(const infra::Function<void()>& onDone);
        void Commit(const UpgradePlan& plan, const infra::Function<void()>& onDone);
        void Append(Mark mark, uint32_t value, const infra::Function<void()>& onDone);
        void Erase(const infra::Function<void()>& onDone);

        bool Active() const;
        const UpgradePlan& Plan() const;
        uint8_t CurrentStep() const;
        Mark LastMark() const;
        uint8_t Retries() const;
        bool ResetForFirstCommandDone() const;

        uint32_t Start() const;
        uint32_t End() const;

    private:
        enum class Kind : uint8_t
        {
            planStep = 0x40,
            planCommitted
        };

        struct Record
        {
            uint16_t magic;
            uint8_t kind;
            uint8_t step;
            uint32_t value;
        };

        static_assert(sizeof(Record) == sizeof(uint64_t));

        static constexpr std::size_t recordsPerRead = 8;
        static_assert(UpgradePlan::maxSteps + 1 <= recordsPerRead);

        void Clear();
        enum class BatchResult : uint8_t
        {
            more,
            end,
            corrupt
        };

        void ReadNextRecords();
        BatchResult ApplyBatch();
        bool Apply(const Record& record);
        void ApplyMark(Mark mark, uint32_t value);
        static uint32_t Encode(const UpgradeStep& step);
        static UpgradeStep Decode(uint32_t value);

    private:
        hal::Flash& flash;
        uint32_t sector;

        UpgradePlan plan;
        bool active = false;
        uint8_t currentStep = 0;
        Mark lastMark = Mark::none;
        uint8_t retries = 0;
        bool resetForFirstCommandDone = false;

        uint32_t nextRecordAddress = 0;
        std::array<Record, recordsPerRead> records{};
        Record record{};
        infra::AutoResetFunction<void()> onRead;
        infra::AutoResetFunction<void()> onWritten;
    };
}
