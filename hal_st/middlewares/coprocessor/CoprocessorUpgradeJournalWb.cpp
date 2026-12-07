#include "hal_st/middlewares/coprocessor/CoprocessorUpgradeJournalWb.hpp"
#include "infra/util/ReallyAssert.hpp"
#include <algorithm>
#include <array>

namespace hal
{
    namespace
    {
        constexpr uint16_t recordSeed = 0x5544;
        constexpr uint16_t crcPolynomial = 0x1021;
        constexpr uint8_t erasedByte = 0xff;

        bool Erased(infra::ConstByteRange range)
        {
            return std::all_of(range.begin(), range.end(), [](uint8_t byte)
                {
                    return byte == erasedByte;
                });
        }

        uint16_t RecordCheck(uint8_t kind, uint8_t step, uint32_t value)
        {
            const std::array<uint8_t, 6> bytes{ kind, step, static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24) };
            uint16_t crc = recordSeed;

            for (auto byte : bytes)
            {
                crc ^= static_cast<uint16_t>(byte << 8);
                for (uint8_t bit = 0; bit != 8; ++bit)
                    crc = static_cast<uint16_t>((crc & 0x8000) != 0 ? (crc << 1) ^ crcPolynomial : crc << 1);
            }

            return crc;
        }
    }

    CoprocessorUpgradeJournalWb::CoprocessorUpgradeJournalWb(hal::Flash& flash, uint32_t sector)
        : flash(flash)
        , sector(sector)
    {
        really_assert(sector < flash.NumberOfSectors());
        really_assert(flash.SizeOfSector(sector) % (recordsPerRead * sizeof(Record)) == 0);
    }

    void CoprocessorUpgradeJournalWb::Read(const infra::Function<void()>& onDone)
    {
        Clear();
        onRead = onDone;
        ReadNextRecords();
    }

    void CoprocessorUpgradeJournalWb::Commit(const UpgradePlan& plan, const infra::Function<void()>& onDone)
    {
        really_assert(plan.refusal == PlanRefusal::none && !plan.steps.empty());

        Clear();
        this->plan = plan;
        onWritten = onDone;
        flash.EraseSectors(sector, sector + 1, [this]()
            {
                for (std::size_t i = 0; i != this->plan.steps.size(); ++i)
                    records[i] = MakeRecord(static_cast<uint8_t>(Kind::planStep), static_cast<uint8_t>(i), Encode(this->plan.steps[i]));
                records[this->plan.steps.size()] = MakeRecord(static_cast<uint8_t>(Kind::planCommitted), 0, static_cast<uint32_t>(this->plan.steps.size()));
                active = true;

                auto size = static_cast<uint32_t>((this->plan.steps.size() + 1) * sizeof(Record));
                flash.WriteBuffer(infra::Head(infra::MakeByteRange(records), size), nextRecordAddress, [this]()
                    {
                        onWritten();
                    });
                nextRecordAddress += size;
            });
    }

    void CoprocessorUpgradeJournalWb::Append(Mark mark, uint32_t value, const infra::Function<void()>& onDone)
    {
        really_assert(active && nextRecordAddress < End());

        record = MakeRecord(static_cast<uint8_t>(mark), currentStep, value);
        ApplyMark(mark, value);
        flash.WriteBuffer(infra::MakeByteRange(record), nextRecordAddress, onDone);
        nextRecordAddress += sizeof(Record);
    }

    void CoprocessorUpgradeJournalWb::Erase(const infra::Function<void()>& onDone)
    {
        Clear();
        flash.EraseSectors(sector, sector + 1, onDone);
    }

    CoprocessorUpgradeJournalWb::Record CoprocessorUpgradeJournalWb::MakeRecord(uint8_t kind, uint8_t step, uint32_t value)
    {
        return Record{ RecordCheck(kind, step, value), kind, step, value };
    }

    bool CoprocessorUpgradeJournalWb::Active() const
    {
        return active;
    }

    const UpgradePlan& CoprocessorUpgradeJournalWb::Plan() const
    {
        return plan;
    }

    uint8_t CoprocessorUpgradeJournalWb::CurrentStep() const
    {
        return currentStep;
    }

    CoprocessorUpgradeJournalWb::Mark CoprocessorUpgradeJournalWb::LastMark() const
    {
        return lastMark;
    }

    uint8_t CoprocessorUpgradeJournalWb::Retries() const
    {
        return retries;
    }

    bool CoprocessorUpgradeJournalWb::ResetForFirstCommandDone() const
    {
        return resetForFirstCommandDone;
    }

    uint32_t CoprocessorUpgradeJournalWb::Start() const
    {
        return flash.AddressOfSector(sector);
    }

    uint32_t CoprocessorUpgradeJournalWb::End() const
    {
        return Start() + flash.SizeOfSector(sector);
    }

    void CoprocessorUpgradeJournalWb::Clear()
    {
        plan = UpgradePlan();
        active = false;
        currentStep = 0;
        lastMark = Mark::none;
        retries = 0;
        resetForFirstCommandDone = false;
        nextRecordAddress = Start();
    }

    void CoprocessorUpgradeJournalWb::ReadNextRecords()
    {
        if (nextRecordAddress == End())
        {
            onRead();
            return;
        }

        auto batch = infra::Head(infra::MakeByteRange(records), recordsPerRead * sizeof(Record));
        flash.ReadBuffer(batch, nextRecordAddress, [this]()
            {
                switch (ApplyBatch())
                {
                    case BatchResult::more:
                        ReadNextRecords();
                        break;
                    case BatchResult::end:
                        onRead();
                        break;
                    case BatchResult::corrupt:
                        Erase([this]()
                            {
                                onRead();
                            });
                        break;
                }
            });
    }

    CoprocessorUpgradeJournalWb::BatchResult CoprocessorUpgradeJournalWb::ApplyBatch()
    {
        for (const auto& entry : records)
        {
            if (Erased(infra::MakeByteRange(entry)))
                return BatchResult::end;

            nextRecordAddress += sizeof(Record);

            if (entry.check != RecordCheck(entry.kind, entry.step, entry.value))
                continue;

            if (!Apply(entry))
                return BatchResult::corrupt;
        }

        return BatchResult::more;
    }

    bool CoprocessorUpgradeJournalWb::Apply(const Record& entry)
    {
        if (entry.kind == static_cast<uint8_t>(Kind::planStep))
        {
            if (active || entry.step != plan.steps.size() || plan.steps.full())
                return false;
            plan.steps.push_back(Decode(entry.value));
            return true;
        }

        if (entry.kind == static_cast<uint8_t>(Kind::planCommitted))
        {
            active = entry.value == plan.steps.size() && !plan.steps.empty();
            return active;
        }

        if (!active || entry.step != currentStep || entry.kind == static_cast<uint8_t>(Mark::none) || entry.kind > static_cast<uint8_t>(Mark::done))
            return false;

        ApplyMark(static_cast<Mark>(entry.kind), entry.value);
        return true;
    }

    void CoprocessorUpgradeJournalWb::ApplyMark(Mark mark, uint32_t value)
    {
        switch (mark)
        {
            case Mark::done:
                ++currentStep;
                lastMark = Mark::none;
                retries = 0;
                resetForFirstCommandDone = false;
                break;
            case Mark::retry:
                lastMark = mark;
                retries = static_cast<uint8_t>(value);
                resetForFirstCommandDone = false;
                break;
            case Mark::resetForFirstCommand:
                lastMark = mark;
                resetForFirstCommandDone = true;
                break;
            default:
                lastMark = mark;
                break;
        }
    }

    uint32_t CoprocessorUpgradeJournalWb::Encode(const UpgradeStep& step)
    {
        return static_cast<uint32_t>(step.action) << 28 | static_cast<uint32_t>(step.slot & 0x0f) << 24 | static_cast<uint32_t>(step.target.major) << 16 | static_cast<uint32_t>(step.target.minor) << 8 | step.target.sub;
    }

    UpgradeStep CoprocessorUpgradeJournalWb::Decode(uint32_t value)
    {
        return { static_cast<UpgradeAction>(value >> 28), static_cast<uint8_t>((value >> 24) & 0x0f), { static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value) } };
    }
}
