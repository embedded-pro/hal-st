#pragma once

#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include "infra/util/ByteRange.hpp"
#include <cstdint>

namespace hal
{
    enum class CoprocessorImageType : uint8_t
    {
        firmwareUpgradeServices,
        wirelessStack
    };

    enum class CoprocessorImageError : uint8_t
    {
        none,
        sizeInvalid,
        footerNotFound,
        typeUnknown,
        integrityFailed
    };

    struct CoprocessorImageFooter
    {
        CoprocessorImageType type = CoprocessorImageType::wirelessStack;
        CoprocessorVersion version;
        bool pairingDataMigration = false;
        uint8_t nvmSections = 0;
    };

    struct CoprocessorImageCheck
    {
        CoprocessorImageError error = CoprocessorImageError::none;
        CoprocessorImageFooter footer;
    };

    constexpr uint32_t coprocessorImageUnit = 0x1000;
    constexpr std::size_t coprocessorImageTrailerSize = 256;

    CoprocessorImageCheck ParseCoprocessorImageTrailer(infra::ConstByteRange trailer, uint32_t imageSize);
}
