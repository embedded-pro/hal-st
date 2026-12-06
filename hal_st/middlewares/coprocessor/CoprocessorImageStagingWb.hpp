#pragma once

#include "hal/interfaces/Flash.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorImageWb.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorUpgradePlanWb.hpp"
#include "infra/util/AutoResetFunction.hpp"
#include "infra/util/BoundedVector.hpp"
#include "infra/util/ByteRange.hpp"
#include "infra/util/Crc.hpp"
#include "infra/util/Function.hpp"
#include "infra/util/MemoryRange.hpp"
#include <array>
#include <cstdint>

namespace hal
{
    class CoprocessorImageIntegrity
    {
    public:
        CoprocessorImageIntegrity() = default;
        CoprocessorImageIntegrity(const CoprocessorImageIntegrity& other) = delete;
        CoprocessorImageIntegrity& operator=(const CoprocessorImageIntegrity& other) = delete;

        virtual void Start() = 0;
        virtual void Update(infra::ConstByteRange data) = 0;
        virtual bool Passed() = 0;

    protected:
        ~CoprocessorImageIntegrity() = default;
    };

    class CoprocessorImageStagingWb
    {
    public:
        static constexpr std::size_t maxSlots = 4;

        struct Slot
        {
            uint32_t firstSector = 0;
            uint32_t numberOfSectors = 0;
        };

        CoprocessorImageStagingWb(hal::Flash& flash, infra::MemoryRange<const Slot> slots);

        uint32_t Capacity(uint8_t slot) const;
        uint32_t SlotStart(uint8_t slot) const;
        uint32_t SlotEnd(uint8_t slot) const;
        uint8_t NumberOfSlots() const;
        hal::Flash& Flash() const;

        void Begin(uint8_t slot, uint32_t size, const infra::Function<void()>& onReady);
        void Write(infra::ConstByteRange data, const infra::Function<void()>& onDone);
        void End(CoprocessorImageIntegrity& integrity, const infra::Function<void(CoprocessorImageCheck)>& onDone);
        void Discard(uint8_t slot, const infra::Function<void()>& onDone);

        void Scan(const infra::Function<void()>& onDone);
        infra::MemoryRange<const StagedCoprocessorImage> Staged() const;

        void CopyTo(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool success)>& onDone);
        void IsCopiedTo(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool copied)>& onDone);

    private:
        struct Descriptor
        {
            uint32_t size;
            uint32_t crc;
            uint32_t reserved;
            uint32_t magic;
        };

        void WriteTail(const infra::Function<void()>& onDone);
        void WriteAligned();
        void Flush(const infra::Function<void()>& onDone);

        void CheckRead(uint32_t offset);
        void CheckTrailer();
        void ReportCheck(CoprocessorImageCheck check);

        void ScanSlot(uint8_t slot);
        void ScanVerify(uint32_t offset);
        void ScanTrailer();

        void ReadDescriptorForCopy(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool)>& onDone, void (CoprocessorImageStagingWb::*next)());
        void EraseTarget();
        void StartVerify();
        void CopyChunk(uint32_t offset);
        void VerifyCopy(uint32_t offset);
        void ReportCopy(bool success);

        const Slot& SlotAt(uint8_t slot) const;
        uint32_t ImageStart(uint8_t slot) const;

    private:
        hal::Flash& flash;
        infra::MemoryRange<const Slot> slots;

        uint8_t slot = 0;
        uint32_t size = 0;
        uint32_t writeAddress = 0;
        std::array<uint8_t, sizeof(uint64_t)> tail{};
        std::size_t tailSize = 0;
        infra::ConstByteRange pending;
        infra::AutoResetFunction<void()> onWritten;

        CoprocessorImageIntegrity* integrity = nullptr;
        infra::Crc32 crc;
        Descriptor descriptor{};
        std::array<uint8_t, coprocessorImageTrailerSize> buffer{};
        infra::ByteRange chunk;
        uint32_t progress = 0;
        infra::AutoResetFunction<void(CoprocessorImageCheck)> onChecked;
        CoprocessorImageCheck check;

        infra::BoundedVector<StagedCoprocessorImage>::WithMaxSize<maxSlots> staged;
        infra::AutoResetFunction<void()> onScanned;
        uint8_t scanSlot = 0;

        hal::Flash* target = nullptr;
        uint32_t targetAddress = 0;
        infra::AutoResetFunction<void(bool)> onCopied;
        void (CoprocessorImageStagingWb::*afterDescriptor)() = nullptr;
    };
}
