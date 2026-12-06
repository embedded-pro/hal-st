#pragma once

#include "hal_st/middlewares/ble_middleware/FirmwareUpgradeServicesWb.hpp"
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
        // Footer type 2: the stack keeps its pairing data in an NVM section below itself; needs upgrade services 2.x
        bool pairingDataMigration = false;
        uint8_t nvmSections = 0;
    };

    struct CoprocessorImageCheck
    {
        CoprocessorImageError error = CoprocessorImageError::none;
        CoprocessorImageFooter footer;
    };

    // The footer layout follows AN5185 section 6.4. NVM sections and flash sizes count in 4 KiB units.
    constexpr uint32_t coprocessorImageUnit = 0x1000;
    constexpr std::size_t coprocessorImageTrailerSize = 256;

    // trailer: the last min(coprocessorImageTrailerSize, imageSize) bytes of the image
    CoprocessorImageCheck ParseCoprocessorImageTrailer(infra::ConstByteRange trailer, uint32_t imageSize);
}
