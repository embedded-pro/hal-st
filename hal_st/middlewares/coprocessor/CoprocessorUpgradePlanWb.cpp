#include "hal_st/middlewares/coprocessor/CoprocessorUpgradePlanWb.hpp"
#include <algorithm>

namespace hal
{
    namespace
    {
        constexpr CoprocessorVersion intermediateServices{ 1, 2, 0 };
        constexpr CoprocessorVersion servicesWithNvmSections{ 2, 0, 0 };

        const StagedCoprocessorImage* Newest(infra::MemoryRange<const StagedCoprocessorImage> images, CoprocessorImageType type)
        {
            const StagedCoprocessorImage* newest = nullptr;

            for (const auto& image : images)
                if (image.footer.type == type && (newest == nullptr || newest->footer.version < image.footer.version))
                    newest = &image;

            return newest;
        }

        const StagedCoprocessorImage* WithVersion(infra::MemoryRange<const StagedCoprocessorImage> images, CoprocessorImageType type, CoprocessorVersion version)
        {
            auto image = std::find_if(images.begin(), images.end(), [type, version](const StagedCoprocessorImage& image)
                {
                    return image.footer.type == type && image.footer.version == version;
                });

            return image != images.end() ? &*image : nullptr;
        }

        uint32_t AlignDown(uint32_t value, uint32_t alignment)
        {
            return value / alignment * alignment;
        }

        bool Fits(const StagedCoprocessorImage& image, uint32_t secureFlashStart, CoprocessorVersion runningServices, const InstallLimits& limits)
        {
            return CoprocessorInstallAddress(image, secureFlashStart, runningServices, limits).has_value();
        }

        class Planner
        {
        public:
            Planner(const CoprocessorInformation& information, infra::MemoryRange<const StagedCoprocessorImage> images, const InstallLimits& limits, const PlanOptions& options, UpgradePlan& plan)
                : information(information)
                , images(images)
                , limits(limits)
                , options(options)
                , plan(plan)
                , services(information.firmwareUpgradeServices)
            {}

            PlanRefusal AddServicesSteps()
            {
                auto newest = Newest(images, CoprocessorImageType::firmwareUpgradeServices);

                if (newest == nullptr || newest->footer.version <= services)
                    return information.firmwareUpgradeServicesUpgradePending ? PlanRefusal::pendingUpgradeWithoutImage : PlanRefusal::none;

                if (services < intermediateServices && servicesWithNvmSections <= newest->footer.version)
                {
                    auto intermediate = WithVersion(images, CoprocessorImageType::firmwareUpgradeServices, intermediateServices);
                    if (intermediate == nullptr)
                        return PlanRefusal::intermediateMissing;

                    if (auto refusal = AddServicesStep(*intermediate); refusal != PlanRefusal::none)
                        return refusal;
                }

                return AddServicesStep(*newest);
            }

            PlanRefusal AddStackSteps()
            {
                auto newest = Newest(images, CoprocessorImageType::wirelessStack);

                if (newest == nullptr || !Wanted(newest->footer.version))
                {
                    if (information.wirelessStack && (!plan.steps.empty() || information.runningFirmware == RunningFirmware::firmwareUpgradeServices))
                        plan.steps.push_back({ UpgradeAction::startWirelessStack, 0, *information.wirelessStack });
                    return PlanRefusal::none;
                }

                if (newest->footer.pairingDataMigration && services < servicesWithNvmSections)
                    return PlanRefusal::stackNeedsNewerServices;

                if (!Fits(*newest, SecureFlashStartForInstall(information, *newest, limits), services, limits))
                    return PlanRefusal::doesNotFit;

                if (information.wirelessStack)
                    plan.steps.push_back({ UpgradeAction::deleteWirelessStack, 0, {} });

                plan.steps.push_back({ UpgradeAction::installWirelessStack, newest->slot, newest->footer.version });
                plan.steps.push_back({ UpgradeAction::startWirelessStack, 0, newest->footer.version });
                return PlanRefusal::none;
            }

        private:
            bool Wanted(CoprocessorVersion stack) const
            {
                if (!information.wirelessStack)
                    return true;

                return options.allowWirelessStackDowngrade ? stack != *information.wirelessStack : *information.wirelessStack < stack;
            }

            PlanRefusal AddServicesStep(const StagedCoprocessorImage& image)
            {
                if (!Fits(image, information.secureFlashStart, services, limits))
                    return PlanRefusal::doesNotFit;

                plan.steps.push_back({ UpgradeAction::installFirmwareUpgradeServices, image.slot, image.footer.version });
                services = image.footer.version;
                return PlanRefusal::none;
            }

        private:
            const CoprocessorInformation& information;
            infra::MemoryRange<const StagedCoprocessorImage> images;
            const InstallLimits& limits;
            const PlanOptions& options;
            UpgradePlan& plan;
            CoprocessorVersion services;
        };
    }

    bool SecureAreaNotReleased(const CoprocessorInformation& information, const InstallLimits& limits)
    {
        return !information.wirelessStack && information.secureFlashStart < limits.lowestSecureFlashStartWithoutStack;
    }

    uint32_t SecureFlashStartForInstall(const CoprocessorInformation& information, const StagedCoprocessorImage& image, const InstallLimits& limits)
    {
        if (image.footer.type != CoprocessorImageType::wirelessStack || !information.wirelessStack)
            return information.secureFlashStart;

        return std::max(information.secureFlashStart, limits.lowestSecureFlashStartWithoutStack);
    }

    std::optional<uint32_t> CoprocessorInstallAddress(const StagedCoprocessorImage& image, uint32_t secureFlashStart, CoprocessorVersion runningServices, const InstallLimits& limits)
    {
        uint32_t below = image.size;
        auto top = std::min(secureFlashStart, limits.flashSize);
        auto pairingDataKept = top < std::min(limits.firmwareUpgradeServicesStart, limits.flashSize);

        if (image.footer.type == CoprocessorImageType::wirelessStack)
        {
            if (image.footer.pairingDataMigration && !pairingDataKept)
                below += image.footer.nvmSections * coprocessorImageUnit;
            else if (!image.footer.pairingDataMigration && runningServices < servicesWithNvmSections)
                below += limits.sectorSize;
        }

        if (top < below || AlignDown(top - below, limits.sectorSize) < limits.lowestAddress)
            return std::nullopt;

        return AlignDown(top - below, limits.sectorSize);
    }

    UpgradePlan MakeCoprocessorUpgradePlan(const CoprocessorInformation& information, infra::MemoryRange<const StagedCoprocessorImage> images, const InstallLimits& limits, const PlanOptions& options)
    {
        UpgradePlan plan;
        if (SecureAreaNotReleased(information, limits))
        {
            plan.refusal = PlanRefusal::secureAreaNotReleased;
            return plan;
        }

        Planner planner(information, images, limits, options, plan);

        plan.refusal = planner.AddServicesSteps();
        if (plan.refusal == PlanRefusal::none)
            plan.refusal = planner.AddStackSteps();
        if (plan.refusal == PlanRefusal::none && plan.steps.empty())
            plan.refusal = PlanRefusal::nothingToDo;
        if (plan.refusal != PlanRefusal::none)
            plan.steps.clear();

        return plan;
    }
}
