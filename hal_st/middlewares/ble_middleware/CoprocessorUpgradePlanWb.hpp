#pragma once

#include "hal_st/middlewares/ble_middleware/CoprocessorImageWb.hpp"
#include "hal_st/middlewares/ble_middleware/FirmwareUpgradeServicesWb.hpp"
#include "infra/util/BoundedVector.hpp"
#include "infra/util/MemoryRange.hpp"
#include <cstdint>
#include <optional>

namespace hal
{
    struct StagedCoprocessorImage
    {
        uint8_t slot = 0;
        uint32_t size = 0;
        CoprocessorImageFooter footer;
    };

    enum class UpgradeAction : uint8_t
    {
        installFirmwareUpgradeServices,
        deleteWirelessStack,
        installWirelessStack,
        startWirelessStack
    };

    struct UpgradeStep
    {
        UpgradeAction action = UpgradeAction::startWirelessStack;
        uint8_t slot = 0;
        CoprocessorVersion target;

        bool operator==(const UpgradeStep& other) const = default;
    };

    enum class PlanRefusal : uint8_t
    {
        none,
        nothingToDo,
        intermediateMissing,
        stackNeedsNewerServices,
        pendingUpgradeWithoutImage,
        doesNotFit,
        layoutOverlap
    };

    struct UpgradePlan
    {
        static constexpr std::size_t maxSteps = 6;

        PlanRefusal refusal = PlanRefusal::none;
        infra::BoundedVector<UpgradeStep>::WithMaxSize<maxSteps> steps;
    };

    struct PlanOptions
    {
        // The upgrade services cannot be downgraded; a stack can, unless anti-rollback is active
        bool allowWirelessStackDowngrade = false;
    };

    struct InstallLimits
    {
        // Offsets in the internal flash
        uint32_t lowestAddress = 0;
        uint32_t flashSize = 0;
        uint32_t sectorSize = 0;
    };

    // Where the image goes for the coprocessor to find it: directly below the secure flash start, as AN5185 section 2.1 computes it
    std::optional<uint32_t> CoprocessorInstallAddress(const StagedCoprocessorImage& image, uint32_t secureFlashStart, CoprocessorVersion runningServices, const InstallLimits& limits);

    UpgradePlan MakeCoprocessorUpgradePlan(const CoprocessorInformation& information, infra::MemoryRange<const StagedCoprocessorImage> images, const InstallLimits& limits, const PlanOptions& options = PlanOptions());
}
