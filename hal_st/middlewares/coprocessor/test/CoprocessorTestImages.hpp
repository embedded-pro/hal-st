#pragma once

#include "hal/interfaces/test_doubles/FlashStub.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorImageStagingWb.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorImageWb.hpp"
#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include <cstdint>
#include <vector>

namespace hal::test
{
    constexpr uint32_t firmwareUpgradeServicesMagic = 0x32279221;
    constexpr uint32_t wirelessStackLegacyMagic = 0x23372991;
    constexpr uint32_t wirelessStackMagic = 0xb10c8b99;
    constexpr uint32_t stSignatureMagic = 0xd3a12c5e;
    constexpr uint32_t customerSignatureMagic = 0xe2b51d4a;
    constexpr uint32_t anyVersion = 0xffffffff;

    inline uint32_t Version(uint8_t major, uint8_t minor, uint8_t sub)
    {
        return static_cast<uint32_t>(major) << 24 | static_cast<uint32_t>(minor) << 16 | static_cast<uint32_t>(sub) << 8;
    }

    inline void AppendWord(std::vector<uint8_t>& image, uint32_t word)
    {
        for (int shift = 0; shift != 32; shift += 8)
            image.push_back(static_cast<uint8_t>(word >> shift));
    }

    inline void AppendSignature(std::vector<uint8_t>& image, uint32_t magic, uint32_t version)
    {
        for (int i = 0; i != 64; ++i)
            image.push_back(static_cast<uint8_t>(0xa0 + i));
        for (uint32_t word : { 0x12341234u, 0xabcdabcdu, 0xffff5740u, version, magic })
            AppendWord(image, word);
    }

    inline std::vector<uint8_t> MakeImage(uint32_t magic, uint32_t version, std::size_t bodySize, uint32_t memorySize = 0x0f0aff20, uint32_t info1 = 0)
    {
        std::vector<uint8_t> image;
        for (std::size_t i = 0; i != bodySize; ++i)
            image.push_back(static_cast<uint8_t>(i * 7 + 1));
        for (uint32_t word : { info1, 0u, memorySize, version, magic })
            AppendWord(image, word);
        AppendSignature(image, stSignatureMagic, version);
        return image;
    }

    inline std::vector<uint8_t> MakeServicesImage(uint8_t major, uint8_t minor, uint8_t sub, std::size_t bodySize = 6000)
    {
        auto version = major == 1 && minor == 2 && sub == 0 ? anyVersion : Version(major, minor, sub);
        return MakeImage(firmwareUpgradeServicesMagic, version, bodySize);
    }

    inline std::vector<uint8_t> MakeStackImage(uint8_t major, uint8_t minor, uint8_t sub, std::size_t bodySize = 10000)
    {
        return MakeImage(wirelessStackMagic, Version(major, minor, sub), bodySize, 0x0f0a0220, 0x040104cd);
    }

    class IntegrityStub
        : public CoprocessorImageIntegrity
    {
    public:
        void Start() override
        {
            seen.clear();
        }

        void Update(infra::ConstByteRange data) override
        {
            seen.insert(seen.end(), data.begin(), data.end());
        }

        bool Passed() override
        {
            return pass;
        }

        bool pass = true;
        std::vector<uint8_t> seen;
    };

    class FirmwareUpgradeServicesFake
        : public FirmwareUpgradeServices
    {
    public:
        static constexpr uint32_t sectorSize = 0x1000;

        FirmwareUpgradeServicesFake(hal::FlashStub& flash, uint32_t installAreaStart, uint32_t servicesStart)
            : flash(flash)
            , installAreaStart(installAreaStart)
            , servicesStart(servicesStart)
        {}

        CoprocessorInformation ReadInformation() const override
        {
            CoprocessorInformation information;
            information.runningFirmware = running;
            information.firmwareUpgradeServices = services;
            information.wirelessStack = stack;
            information.wirelessStackType = stack ? 1 : 0;
            information.secureFlashStart = stack || secureAreaKept ? stackStart : servicesStart;
            information.firmwareUpgradeServicesUpgradePending = pending;
            if (running == RunningFirmware::firmwareUpgradeServices)
                information.lastFirmwareUpgradeServicesState = pending ? 0x20 : 0x00;
            return information;
        }

        void RequestFirmwareUpgradeServices() override
        {
            running = RunningFirmware::firmwareUpgradeServices;
            resetRequested = true;
        }

        Status GetStatus() override
        {
            ++statusRequests;
            if (deferredInstall && --pollsUntilInstalled == 0)
            {
                Install(*deferredInstall);
                deferredInstall = std::nullopt;
            }
            if (errorUntilReset)
                return { State::error, 0x0f };
            if (errorPolls != 0)
            {
                --errorPolls;
                return { State::error, 0x0f };
            }
            if (busyPolls != 0)
            {
                --busyPolls;
                return { busyState, 0 };
            }
            if (falseError)
                return { State::error, 0x0f };
            return { State::idle, 0 };
        }

        bool Upgrade() override
        {
            ++upgrades;
            auto image = FindImage();
            if (abortKeepingSecureArea)
            {
                stack = std::nullopt;
                secureAreaKept = true;
            }
            else if (image && idlePollsBeforeInstalled != 0)
            {
                deferredInstall = image;
                pollsUntilInstalled = idlePollsBeforeInstalled;
            }
            else if (image)
                Install(*image);
            busyPolls = 2;
            busyState = State::wirelessStackUpgradeOngoing;
            errorPolls = errorPollsAfterCommand;
            resetRequested = resetDuringCommand;
            return !falseError;
        }

        bool DeleteWirelessStack() override
        {
            ++deletes;
            if (pending || !stack)
                return false;

            stack = std::nullopt;
            busyPolls = 1;
            busyState = State::serviceOngoing;
            resetRequested = resetDuringCommand;
            return !falseError;
        }

        bool StartWirelessStack() override
        {
            ++starts;
            if (stack)
                running = RunningFirmware::wirelessStack;
            resetRequested = true;
            return true;
        }

        void ResetDevice() override
        {
            errorUntilReset = false;
            resetRequested = true;
        }

        std::optional<uint32_t> ImageEnd() const
        {
            auto top = (stack ? stackStart : servicesStart) / sectorSize;
            for (auto sector = top; sector > installAreaStart / sectorSize; --sector)
            {
                const auto& data = flash.sectors[sector - 1];
                for (auto i = data.size(); i >= 4; i -= 4)
                    if (data[i - 1] != 0xff || data[i - 2] != 0xff || data[i - 3] != 0xff || data[i - 4] != 0xff)
                        return (sector - 1) * sectorSize + static_cast<uint32_t>(i);
            }
            return std::nullopt;
        }

        std::optional<CoprocessorImageFooter> FindImage() const
        {
            auto end = ImageEnd();
            if (!end || *end < coprocessorImageTrailerSize)
                return std::nullopt;

            std::vector<uint8_t> trailer;
            for (auto address = *end - coprocessorImageTrailerSize; address != *end; ++address)
                trailer.push_back(flash.sectors[address / sectorSize][address % sectorSize]);

            auto check = ParseCoprocessorImageTrailer(infra::MakeRange(trailer), 0x100000);
            if (check.error != CoprocessorImageError::none)
                return std::nullopt;

            return check.footer;
        }

        void Install(const CoprocessorImageFooter& footer)
        {
            if (footer.type == CoprocessorImageType::firmwareUpgradeServices)
                InstallServices(footer);
            else if (!footer.pairingDataMigration || services.major >= 2)
            {
                stack = footer.version;
                stackStart = servicesStart - 3 * sectorSize;
            }

            if (!hangPending)
                EraseImage();
        }

        void InstallServices(const CoprocessorImageFooter& footer)
        {
            if (services < CoprocessorVersion{ 1, 2, 0 } && footer.version.major >= 2)
            {
                pending = true;
                return;
            }

            if (hangPending)
            {
                pending = true;
                return;
            }

            services = footer.version;
            pending = false;
        }

        void EraseImage()
        {
            auto top = (stack ? stackStart : servicesStart) / sectorSize;
            for (auto sector = installAreaStart / sectorSize; sector < top; ++sector)
                std::fill(flash.sectors[sector].begin(), flash.sectors[sector].end(), 0xff);
        }

        hal::FlashStub& flash;
        uint32_t installAreaStart;
        uint32_t servicesStart;

        RunningFirmware running = RunningFirmware::wirelessStack;
        CoprocessorVersion services{ 1, 1, 1 };
        std::optional<CoprocessorVersion> stack = CoprocessorVersion{ 1, 17, 0 };
        uint32_t stackStart = 0;
        bool pending = false;

        bool resetRequested = false;
        bool resetDuringCommand = true;
        bool falseError = false;
        bool errorUntilReset = false;
        bool hangPending = false;
        bool abortKeepingSecureArea = false;
        bool secureAreaKept = false;
        uint8_t busyPolls = 0;
        uint8_t errorPolls = 0;
        uint8_t errorPollsAfterCommand = 0;
        uint16_t idlePollsBeforeInstalled = 0;
        uint16_t pollsUntilInstalled = 0;
        std::optional<CoprocessorImageFooter> deferredInstall;
        State busyState = State::idle;

        int statusRequests = 0;
        int upgrades = 0;
        int deletes = 0;
        int starts = 0;
    };
}
