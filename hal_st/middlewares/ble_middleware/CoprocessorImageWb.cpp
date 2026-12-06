#include "hal_st/middlewares/ble_middleware/CoprocessorImageWb.hpp"

namespace hal
{
    namespace
    {
        constexpr uint32_t footerSize = 20;
        constexpr uint32_t firmwareUpgradeServicesMagic = 0x32279221;
        constexpr uint32_t wirelessStackLegacyMagic = 0x23372991;
        constexpr uint32_t wirelessStackMagic = 0xb10c8b99;
        constexpr uint32_t stSignatureMagic = 0xd3a12c5e;
        constexpr uint32_t customerSignatureMagic = 0xe2b51d4a;
        constexpr uint8_t footerTypeWithNvmSection = 0x02;
        // Upgrade services 1.2.0 carry this version so that every earlier version accepts them
        constexpr uint32_t anyVersion = 0xffffffff;
        constexpr std::size_t maxSignatures = 2;

        // Footer words, counted back from the end of the footer
        constexpr std::size_t magicWord = 1;
        constexpr std::size_t versionWord = 2;
        constexpr std::size_t memorySizeWord = 3;
        constexpr std::size_t info1Word = 5;

        uint32_t WordBefore(infra::ConstByteRange trailer, std::size_t end, std::size_t word)
        {
            auto offset = end - word * sizeof(uint32_t);
            return static_cast<uint32_t>(trailer[offset]) | static_cast<uint32_t>(trailer[offset + 1]) << 8 | static_cast<uint32_t>(trailer[offset + 2]) << 16 | static_cast<uint32_t>(trailer[offset + 3]) << 24;
        }

        bool IsSignature(uint32_t magic)
        {
            return magic == stSignatureMagic || magic == customerSignatureMagic;
        }

        // Returns the end of the image body footer, or 0 when the signature footers do not chain
        std::size_t SkipSignatures(infra::ConstByteRange trailer)
        {
            std::size_t end = trailer.size();

            for (std::size_t i = 0; i != maxSignatures && end >= footerSize && IsSignature(WordBefore(trailer, end, magicWord)); ++i)
            {
                auto signatureSize = WordBefore(trailer, end, memorySizeWord) & 0xff;
                if (signatureSize % sizeof(uint32_t) != 0 || end < 2 * footerSize + signatureSize)
                    return 0;

                end -= footerSize + signatureSize;
            }

            return end >= footerSize ? end : 0;
        }

        CoprocessorVersion ToVersion(uint32_t word)
        {
            return { static_cast<uint8_t>(word >> 24), static_cast<uint8_t>(word >> 16), static_cast<uint8_t>(word >> 8) };
        }

        CoprocessorImageCheck ParseBodyFooter(infra::ConstByteRange trailer, std::size_t end)
        {
            CoprocessorImageCheck check;
            auto magic = WordBefore(trailer, end, magicWord);
            auto version = WordBefore(trailer, end, versionWord);

            if (magic == firmwareUpgradeServicesMagic)
            {
                check.footer.type = CoprocessorImageType::firmwareUpgradeServices;
                check.footer.version = version == anyVersion ? CoprocessorVersion{ 1, 2, 0 } : ToVersion(version);
                return check;
            }

            if (magic != wirelessStackLegacyMagic && magic != wirelessStackMagic)
                return { CoprocessorImageError::typeUnknown, {} };

            check.footer.type = CoprocessorImageType::wirelessStack;
            check.footer.version = ToVersion(version);
            check.footer.pairingDataMigration = static_cast<uint8_t>(WordBefore(trailer, end, memorySizeWord) >> 8) == footerTypeWithNvmSection;
            if (check.footer.pairingDataMigration)
                check.footer.nvmSections = static_cast<uint8_t>(WordBefore(trailer, end, info1Word) >> 8);

            return check;
        }
    }

    CoprocessorImageCheck ParseCoprocessorImageTrailer(infra::ConstByteRange trailer, uint32_t imageSize)
    {
        if (imageSize % sizeof(uint32_t) != 0 || imageSize < footerSize || trailer.size() > imageSize || trailer.size() % sizeof(uint32_t) != 0)
            return { CoprocessorImageError::sizeInvalid, {} };

        auto end = SkipSignatures(trailer);
        if (end == 0)
            return { CoprocessorImageError::footerNotFound, {} };

        return ParseBodyFooter(trailer, end);
    }
}
