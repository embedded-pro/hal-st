#include "hal_st/middlewares/coprocessor/CoprocessorImageStagingWb.hpp"
#include "infra/event/EventDispatcher.hpp"
#include "infra/util/ReallyAssert.hpp"
#include <algorithm>

namespace hal
{
    namespace
    {
        constexpr uint32_t descriptorMagic = 0x43495354;
        constexpr uint8_t erasedByte = 0xff;
        constexpr uint32_t erasedWord = 0xffffffff;
        constexpr uint32_t writeUnit = sizeof(uint64_t);

        uint32_t RoundUp(uint32_t value, uint32_t multiple)
        {
            return (value + multiple - 1) / multiple * multiple;
        }
    }

    CoprocessorImageStagingWb::CoprocessorImageStagingWb(hal::Flash& flash, infra::MemoryRange<const Slot> slots)
        : flash(flash)
        , slots(slots)
    {
        really_assert(slots.size() <= maxSlots);
        for (std::size_t i = 0; i != slots.size(); ++i)
        {
            really_assert(slots[i].numberOfSectors != 0 && slots[i].firstSector + slots[i].numberOfSectors <= flash.NumberOfSectors());
            for (std::size_t j = 0; j != i; ++j)
                really_assert(slots[i].firstSector + slots[i].numberOfSectors <= slots[j].firstSector || slots[j].firstSector + slots[j].numberOfSectors <= slots[i].firstSector);
        }
    }

    uint32_t CoprocessorImageStagingWb::Capacity(uint8_t slot) const
    {
        return SlotEnd(slot) - ImageStart(slot);
    }

    uint32_t CoprocessorImageStagingWb::SlotStart(uint8_t slot) const
    {
        return flash.AddressOfSector(SlotAt(slot).firstSector);
    }

    uint32_t CoprocessorImageStagingWb::SlotEnd(uint8_t slot) const
    {
        return flash.AddressOfSector(SlotAt(slot).firstSector + SlotAt(slot).numberOfSectors);
    }

    uint8_t CoprocessorImageStagingWb::NumberOfSlots() const
    {
        return static_cast<uint8_t>(slots.size());
    }

    hal::Flash& CoprocessorImageStagingWb::Flash() const
    {
        return flash;
    }

    void CoprocessorImageStagingWb::Begin(uint8_t slot, uint32_t size, const infra::Function<void()>& onReady)
    {
        really_assert(size != 0 && size <= Capacity(slot));

        this->slot = slot;
        this->size = size;
        writeAddress = ImageStart(slot);
        tailSize = 0;
        onWritten = onReady;
        staged.erase(std::remove_if(staged.begin(), staged.end(), [slot](const StagedCoprocessorImage& image)
                         {
                             return image.slot == slot;
                         }),
            staged.end());

        flash.EraseSectors(SlotAt(slot).firstSector, SlotAt(slot).firstSector + SlotAt(slot).numberOfSectors, [this]()
            {
                onWritten();
            });
    }

    void CoprocessorImageStagingWb::Write(infra::ConstByteRange data, const infra::Function<void()>& onDone)
    {
        really_assert(writeAddress + tailSize + data.size() <= ImageStart(slot) + size);

        pending = data;
        onWritten = onDone;

        if (tailSize != 0)
        {
            auto copied = std::min(tail.size() - tailSize, pending.size());
            std::copy_n(pending.begin(), copied, tail.begin() + tailSize);
            tailSize += copied;
            pending = infra::DiscardHead(pending, copied);

            if (tailSize == tail.size())
            {
                WriteTail([this]()
                    {
                        WriteAligned();
                    });
                return;
            }
        }

        WriteAligned();
    }

    void CoprocessorImageStagingWb::End(CoprocessorImageIntegrity& integrity, const infra::Function<void(CoprocessorImageCheck)>& onDone)
    {
        really_assert(writeAddress + tailSize == ImageStart(slot) + size);

        this->integrity = &integrity;
        onChecked = onDone;
        Flush([this]()
            {
                this->integrity->Start();
                crc.Reset();
                CheckRead(0);
            });
    }

    void CoprocessorImageStagingWb::Discard(uint8_t slot, const infra::Function<void()>& onDone)
    {
        staged.erase(std::remove_if(staged.begin(), staged.end(), [slot](const StagedCoprocessorImage& image)
                         {
                             return image.slot == slot;
                         }),
            staged.end());
        flash.EraseSectors(SlotAt(slot).firstSector, SlotAt(slot).firstSector + SlotAt(slot).numberOfSectors, onDone);
    }

    void CoprocessorImageStagingWb::Scan(const infra::Function<void()>& onDone)
    {
        staged.clear();
        onScanned = onDone;
        ScanSlot(0);
    }

    infra::MemoryRange<const StagedCoprocessorImage> CoprocessorImageStagingWb::Staged() const
    {
        return infra::MakeRange(staged);
    }

    void CoprocessorImageStagingWb::CopyTo(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool success)>& onDone)
    {
        ReadDescriptorForCopy(slot, target, address, onDone, &CoprocessorImageStagingWb::EraseTarget);
    }

    void CoprocessorImageStagingWb::IsCopiedTo(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool copied)>& onDone)
    {
        ReadDescriptorForCopy(slot, target, address, onDone, &CoprocessorImageStagingWb::StartVerify);
    }

    void CoprocessorImageStagingWb::ReadDescriptorForCopy(uint8_t slot, hal::Flash& target, uint32_t address, const infra::Function<void(bool)>& onDone, void (CoprocessorImageStagingWb::*next)())
    {
        this->slot = slot;
        this->target = &target;
        targetAddress = address;
        onCopied = onDone;
        afterDescriptor = next;

        flash.ReadBuffer(infra::MakeByteRange(descriptor), SlotStart(slot), [this]()
            {
                if (descriptor.magic != descriptorMagic || descriptor.size > Capacity(this->slot) || descriptor.size == 0)
                {
                    ReportCopy(false);
                    return;
                }

                size = descriptor.size;
                crc.Reset();
                (this->*afterDescriptor)();
            });
    }

    void CoprocessorImageStagingWb::EraseTarget()
    {
        target->EraseSectors(target->SectorOfAddress(targetAddress), target->SectorOfAddress(targetAddress + size - 1) + 1, [this]()
            {
                CopyChunk(0);
            });
    }

    void CoprocessorImageStagingWb::StartVerify()
    {
        VerifyCopy(0);
    }

    void CoprocessorImageStagingWb::WriteTail(const infra::Function<void()>& onDone)
    {
        flash.WriteBuffer(infra::MakeByteRange(tail), writeAddress, onDone);
        writeAddress += tail.size();
        tailSize = 0;
    }

    void CoprocessorImageStagingWb::WriteAligned()
    {
        auto alignedSize = pending.size() - pending.size() % tail.size();
        auto aligned = infra::Head(pending, alignedSize);
        auto rest = infra::DiscardHead(pending, alignedSize);

        if (!rest.empty())
        {
            std::copy(rest.begin(), rest.end(), tail.begin());
            tailSize = rest.size();
        }

        if (aligned.empty())
        {
            infra::EventDispatcher::Instance().Schedule([this]()
                {
                    onWritten();
                });
            return;
        }

        auto address = writeAddress;
        writeAddress += alignedSize;
        flash.WriteBuffer(aligned, address, [this]()
            {
                onWritten();
            });
    }

    void CoprocessorImageStagingWb::Flush(const infra::Function<void()>& onDone)
    {
        if (tailSize == 0)
        {
            infra::EventDispatcher::Instance().Schedule(onDone);
            return;
        }

        std::fill(tail.begin() + tailSize, tail.end(), erasedByte);
        WriteTail(onDone);
    }

    void CoprocessorImageStagingWb::CheckRead(uint32_t offset)
    {
        if (offset == size)
        {
            CheckTrailer();
            return;
        }

        progress = offset;
        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), size - offset));
        flash.ReadBuffer(chunk, ImageStart(slot) + offset, [this]()
            {
                integrity->Update(chunk);
                crc.Update(chunk);
                CheckRead(progress + static_cast<uint32_t>(chunk.size()));
            });
    }

    void CoprocessorImageStagingWb::CheckTrailer()
    {
        if (!integrity->Passed())
        {
            ReportCheck({ CoprocessorImageError::integrityFailed, {} });
            return;
        }

        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), size));
        flash.ReadBuffer(chunk, ImageStart(slot) + size - static_cast<uint32_t>(chunk.size()), [this]()
            {
                check = ParseCoprocessorImageTrailer(chunk, size);
                if (check.error != CoprocessorImageError::none)
                {
                    ReportCheck(check);
                    return;
                }

                descriptor = Descriptor{ size, crc.Result(), erasedWord, descriptorMagic };
                flash.WriteBuffer(infra::MakeByteRange(descriptor), SlotStart(slot), [this]()
                    {
                        staged.push_back({ slot, size, check.footer });
                        ReportCheck(check);
                    });
            });
    }

    void CoprocessorImageStagingWb::ReportCheck(CoprocessorImageCheck check)
    {
        onChecked(check);
    }

    void CoprocessorImageStagingWb::ScanSlot(uint8_t slot)
    {
        if (slot == slots.size())
        {
            onScanned();
            return;
        }

        scanSlot = slot;
        flash.ReadBuffer(infra::MakeByteRange(descriptor), SlotStart(slot), [this]()
            {
                if (descriptor.magic == descriptorMagic && descriptor.size != 0 && descriptor.size <= Capacity(scanSlot))
                {
                    crc.Reset();
                    ScanVerify(0);
                }
                else
                    ScanSlot(scanSlot + 1);
            });
    }

    void CoprocessorImageStagingWb::ScanVerify(uint32_t offset)
    {
        if (offset == descriptor.size)
        {
            if (crc.Result() == descriptor.crc)
                ScanTrailer();
            else
                ScanSlot(scanSlot + 1);
            return;
        }

        progress = offset;
        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), descriptor.size - offset));
        flash.ReadBuffer(chunk, ImageStart(scanSlot) + offset, [this]()
            {
                crc.Update(chunk);
                ScanVerify(progress + static_cast<uint32_t>(chunk.size()));
            });
    }

    void CoprocessorImageStagingWb::ScanTrailer()
    {
        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), descriptor.size));
        flash.ReadBuffer(chunk, ImageStart(scanSlot) + descriptor.size - static_cast<uint32_t>(chunk.size()), [this]()
            {
                auto parsed = ParseCoprocessorImageTrailer(chunk, descriptor.size);
                if (parsed.error == CoprocessorImageError::none)
                    staged.push_back({ scanSlot, descriptor.size, parsed.footer });

                ScanSlot(scanSlot + 1);
            });
    }

    void CoprocessorImageStagingWb::CopyChunk(uint32_t offset)
    {
        if (offset == size)
        {
            if (crc.Result() != descriptor.crc)
            {
                ReportCopy(false);
                return;
            }

            crc.Reset();
            VerifyCopy(0);
            return;
        }

        progress = offset;
        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), size - offset));
        flash.ReadBuffer(chunk, ImageStart(slot) + offset, [this]()
            {
                crc.Update(chunk);
                auto padded = RoundUp(static_cast<uint32_t>(chunk.size()), writeUnit);
                std::fill(buffer.begin() + chunk.size(), buffer.begin() + padded, erasedByte);
                target->WriteBuffer(infra::Head(infra::MakeByteRange(buffer), padded), targetAddress + progress, [this]()
                    {
                        CopyChunk(progress + static_cast<uint32_t>(chunk.size()));
                    });
            });
    }

    void CoprocessorImageStagingWb::VerifyCopy(uint32_t offset)
    {
        if (offset == size)
        {
            ReportCopy(crc.Result() == descriptor.crc);
            return;
        }

        progress = offset;
        chunk = infra::Head(infra::MakeByteRange(buffer), std::min<std::size_t>(buffer.size(), size - offset));
        target->ReadBuffer(chunk, targetAddress + offset, [this]()
            {
                crc.Update(chunk);
                VerifyCopy(progress + static_cast<uint32_t>(chunk.size()));
            });
    }

    void CoprocessorImageStagingWb::ReportCopy(bool success)
    {
        onCopied(success);
    }

    const CoprocessorImageStagingWb::Slot& CoprocessorImageStagingWb::SlotAt(uint8_t slot) const
    {
        really_assert(slot < slots.size());
        return slots[slot];
    }

    uint32_t CoprocessorImageStagingWb::ImageStart(uint8_t slot) const
    {
        return SlotStart(slot) + sizeof(Descriptor);
    }
}
