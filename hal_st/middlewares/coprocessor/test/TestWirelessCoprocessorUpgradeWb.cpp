#include "hal_st/middlewares/coprocessor/WirelessCoprocessorUpgradeWb.hpp"
#include "hal_st/middlewares/coprocessor/test/CoprocessorTestImages.hpp"
#include "infra/timer/test_helper/ClockFixture.hpp"
#include "gtest/gtest.h"
#include <algorithm>
#include <optional>
#include <vector>

namespace
{
    using Result = hal::WirelessCoprocessorUpgradeWb::Result;
    using UpgradeAction = hal::UpgradeAction;
    using Region = hal::WirelessCoprocessorUpgradeWb::Region;

    constexpr uint32_t sector = 0x1000;
    constexpr uint32_t journalSector = 30;
    constexpr uint32_t servicesStart = 60 * sector;

    class EraseCountingFlash
        : public hal::FlashStub
    {
    public:
        using hal::FlashStub::FlashStub;

        void EraseSectors(uint32_t beginIndex, uint32_t endIndex, infra::Function<void()> onDone) override
        {
            if (beginIndex > journalSector)
                ++installAreaErases;
            hal::FlashStub::EraseSectors(beginIndex, endIndex, onDone);
        }

        int installAreaErases = 0;
    };

    class WirelessCoprocessorUpgradeWbTest
        : public testing::Test
        , public infra::ClockFixture
    {
    public:
        WirelessCoprocessorUpgradeWbTest()
        {
            fake.stackStart = 36 * sector;
            Boot();
            ExecuteAllActions();
            outcomes.clear();
        }

        void Boot()
        {
            upgrade.reset();
            staging.emplace(stagingFlash, infra::MakeRange(slots));
            upgrade.emplace(internalFlash, journalSector, *staging, fake, infra::MakeRange(regions), [this](hal::WirelessCoprocessorUpgradeWb::Outcome outcome)
                {
                    outcomes.push_back(outcome);
                });
            upgrade->Resume(fake.running);
        }

        void Stage(uint8_t slot, const std::vector<uint8_t>& image)
        {
            staging->Begin(slot, static_cast<uint32_t>(image.size()), []() {});
            ExecuteAllActions();
            staging->Write(infra::MakeRange(image), []() {});
            ExecuteAllActions();
            staging->End(integrity, [](hal::CoprocessorImageCheck) {});
            ExecuteAllActions();
        }

        void StageBenchImages()
        {
            Stage(0, hal::test::MakeServicesImage(1, 2, 0));
            Stage(1, hal::test::MakeServicesImage(2, 2, 0));
            Stage(2, hal::test::MakeStackImage(1, 24, 0));
        }

        bool Finished() const
        {
            return !outcomes.empty() && outcomes.back().result != Result::stepDone && outcomes.back().result != Result::idle;
        }

        void Run(bool rebootOnReset = true)
        {
            for (int i = 0; i != 5000 && !Finished(); ++i)
            {
                ForwardTime(std::chrono::milliseconds(100));
                if (fake.resetRequested && rebootOnReset)
                {
                    fake.resetRequested = false;
                    Boot();
                }
            }
        }

        void StartPlan(const hal::UpgradePlan& plan)
        {
            outcomes.clear();
            upgrade->Start(plan);
            Run();
        }

        std::vector<Result> Results() const
        {
            std::vector<Result> results;
            for (const auto& outcome : outcomes)
                results.push_back(outcome.result);
            return results;
        }

        EraseCountingFlash internalFlash{ 64, sector };
        hal::FlashStub stagingFlash{ 32, sector };
        std::array<hal::CoprocessorImageStagingWb::Slot, 3> slots{ { { 0, 8 }, { 8, 8 }, { 16, 8 } } };
        std::array<Region, 1> regions{ { { 0, journalSector* sector } } };
        hal::test::FirmwareUpgradeServicesFake fake{ internalFlash, (journalSector + 1) * sector, servicesStart };
        hal::test::IntegrityStub integrity;
        std::optional<hal::CoprocessorImageStagingWb> staging;
        std::optional<hal::WirelessCoprocessorUpgradeWb> upgrade;
        std::vector<hal::WirelessCoprocessorUpgradeWb::Outcome> outcomes;
    };
}

TEST_F(WirelessCoprocessorUpgradeWbTest, reports_idle_without_plan)
{
    Boot();
    ExecuteAllActions();

    ASSERT_EQ(1, outcomes.size());
    EXPECT_EQ(Result::idle, outcomes[0].result);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 1, 1 }), outcomes[0].information.firmwareUpgradeServices);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, bench_upgrade_completes_across_resets_and_false_errors)
{
    fake.falseError = true;
    StageBenchImages();

    auto plan = upgrade->MakePlan();
    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    ASSERT_EQ(5, plan.steps.size());
    StartPlan(plan);

    EXPECT_EQ((std::vector<Result>{ Result::stepDone, Result::stepDone, Result::stepDone, Result::stepDone, Result::stepDone, Result::planDone }), Results());
    EXPECT_EQ((hal::CoprocessorVersion{ 2, 2, 0 }), fake.services);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), fake.stack);
    EXPECT_EQ(hal::RunningFirmware::wirelessStack, fake.running);
    EXPECT_EQ(3, fake.upgrades);
    EXPECT_EQ(1, fake.deletes);
    EXPECT_TRUE(std::any_of(outcomes.begin(), outcomes.end(), [](const hal::WirelessCoprocessorUpgradeWb::Outcome& outcome)
        {
            return outcome.lastStatus.state == hal::FirmwareUpgradeServices::State::error && outcome.lastStatus.errorCode == 0x0f;
        }));
}

TEST_F(WirelessCoprocessorUpgradeWbTest, upgrade_completes_without_resets_during_commands)
{
    fake.resetDuringCommand = false;
    StageBenchImages();

    StartPlan(upgrade->MakePlan());

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), fake.stack);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, false_error_before_busy_does_not_end_the_command)
{
    fake.resetDuringCommand = false;
    fake.errorPollsAfterCommand = 3;
    StageBenchImages();

    StartPlan(upgrade->MakePlan());

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_EQ(3, fake.upgrades);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, stack_downgrade_completes)
{
    fake.services = { 2, 2, 0 };
    fake.stack = hal::CoprocessorVersion{ 1, 24, 0 };
    fake.stackStart = 50 * sector;
    Boot();
    ExecuteAllActions();
    Stage(2, hal::test::MakeStackImage(1, 23, 0));

    EXPECT_EQ(hal::PlanRefusal::nothingToDo, upgrade->MakePlan().refusal);

    hal::PlanOptions options;
    options.allowWirelessStackDowngrade = true;
    StartPlan(upgrade->MakePlan(options));

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 23, 0 }), fake.stack);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, install_still_running_after_a_reset_is_not_copied_again)
{
    fake.services = { 2, 2, 0 };
    fake.stack = hal::CoprocessorVersion{ 1, 24, 0 };
    fake.stackStart = 50 * sector;
    fake.idlePollsBeforeInstalled = 2;
    Boot();
    ExecuteAllActions();
    Stage(2, hal::test::MakeStackImage(1, 23, 0));
    internalFlash.installAreaErases = 0;

    hal::PlanOptions options;
    options.allowWirelessStackDowngrade = true;
    StartPlan(upgrade->MakePlan(options));

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 23, 0 }), fake.stack);
    EXPECT_EQ(1, fake.upgrades);
    EXPECT_EQ(1, internalFlash.installAreaErases);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, install_that_leaves_the_secure_area_without_stack_stops_without_retry)
{
    fake.services = { 2, 2, 0 };
    fake.stack = hal::CoprocessorVersion{ 1, 24, 0 };
    fake.stackStart = 50 * sector;
    fake.abortKeepingSecureArea = true;
    Boot();
    ExecuteAllActions();
    Stage(2, hal::test::MakeStackImage(1, 23, 0));

    hal::PlanOptions options;
    options.allowWirelessStackDowngrade = true;
    StartPlan(upgrade->MakePlan(options));

    ASSERT_EQ(Result::secureAreaNotReleased, outcomes.back().result);
    EXPECT_EQ(UpgradeAction::installWirelessStack, outcomes.back().action);
    EXPECT_EQ(1, fake.upgrades);
    EXPECT_EQ(hal::PlanRefusal::secureAreaNotReleased, upgrade->MakePlan(options).refusal);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, pending_services_upgrade_is_finished_before_the_delete)
{
    fake.running = hal::RunningFirmware::firmwareUpgradeServices;
    fake.pending = true;
    Boot();
    ExecuteAllActions();
    StageBenchImages();

    auto plan = upgrade->MakePlan();
    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    StartPlan(plan);

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_FALSE(fake.pending);
    EXPECT_EQ(1, fake.deletes);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), fake.stack);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, delete_is_not_sent_while_services_upgrade_is_pending)
{
    fake.running = hal::RunningFirmware::firmwareUpgradeServices;
    fake.pending = true;
    Boot();
    ExecuteAllActions();

    hal::UpgradePlan plan;
    plan.steps.push_back({ UpgradeAction::deleteWirelessStack, 0, {} });
    StartPlan(plan);

    ASSERT_EQ(Result::stepFailed, outcomes.back().result);
    EXPECT_EQ(UpgradeAction::deleteWirelessStack, outcomes.back().action);
    EXPECT_EQ(0, fake.deletes);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, install_that_does_not_show_in_the_table_is_retried_then_reported)
{
    Stage(2, hal::test::MakeStackImage(1, 24, 0));
    fake.stackStart = 50 * sector;
    Boot();
    ExecuteAllActions();

    hal::UpgradePlan plan;
    plan.steps.push_back({ UpgradeAction::installWirelessStack, 2, { 1, 24, 0 } });
    StartPlan(plan);

    ASSERT_EQ(Result::stepFailed, outcomes.back().result);
    EXPECT_EQ(UpgradeAction::installWirelessStack, outcomes.back().action);
    EXPECT_EQ(3, fake.upgrades);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 17, 0 }), fake.stack);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, step_already_done_before_a_reset_is_not_repeated)
{
    StageBenchImages();
    auto plan = upgrade->MakePlan();
    fake.services = { 1, 2, 0 };

    StartPlan(plan);

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_EQ(2, fake.upgrades);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, command_that_never_ends_requires_a_power_cycle)
{
    fake.resetDuringCommand = false;
    fake.busyState = hal::FirmwareUpgradeServices::State::firmwareUpgradeServicesUpgradeOngoing;
    StageBenchImages();
    outcomes.clear();
    upgrade->Start(upgrade->MakePlan());

    for (int i = 0; i != 4000 && !Finished(); ++i)
    {
        ForwardTime(std::chrono::milliseconds(100));
        fake.busyPolls = 255;
        if (fake.resetRequested)
        {
            fake.resetRequested = false;
            Boot();
        }
    }
    ASSERT_EQ(Result::powerCycleRequired, outcomes.back().result);
    EXPECT_EQ(UpgradeAction::installFirmwareUpgradeServices, outcomes.back().action);

    fake.busyPolls = 0;
    outcomes.clear();
    Boot();
    Run();
    EXPECT_EQ(Result::planDone, outcomes.back().result);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, coprocessor_that_never_reports_ready_requires_a_power_cycle)
{
    StageBenchImages();
    outcomes.clear();
    upgrade->Start(upgrade->MakePlan());
    Run(false);
    ASSERT_TRUE(fake.resetRequested);

    upgrade.reset();
    staging.emplace(stagingFlash, infra::MakeRange(slots));
    upgrade.emplace(internalFlash, journalSector, *staging, fake, infra::MakeRange(regions), [this](hal::WirelessCoprocessorUpgradeWb::Outcome outcome)
        {
            outcomes.push_back(outcome);
        });
    ForwardTime(std::chrono::seconds(10));

    ASSERT_FALSE(outcomes.empty());
    EXPECT_EQ(Result::powerCycleRequired, outcomes.back().result);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, services_that_never_ran_get_one_reset_before_the_first_command)
{
    fake.errorUntilReset = true;
    StageBenchImages();

    StartPlan(upgrade->MakePlan());

    EXPECT_EQ(Result::planDone, outcomes.back().result);
    EXPECT_FALSE(fake.errorUntilReset);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, layout_overlap_refuses_the_plan)
{
    regions[0].end = (journalSector + 1) * sector;
    StageBenchImages();

    auto overlaps = upgrade->CheckLayout();
    ASSERT_EQ(1, overlaps.size());
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Area::journal, overlaps[0].area);
    EXPECT_EQ(0, overlaps[0].region);
    EXPECT_EQ(hal::PlanRefusal::layoutOverlap, upgrade->MakePlan().refusal);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, install_area_overlapping_application_is_reported)
{
    regions[0].end = 35 * sector;
    StageBenchImages();

    auto overlaps = upgrade->CheckLayout();

    ASSERT_FALSE(overlaps.empty());
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Area::journal, overlaps[0].area);
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Area::installArea, overlaps[1].area);
}

TEST_F(WirelessCoprocessorUpgradeWbTest, stack_install_area_is_checked_where_it_goes_after_the_delete)
{
    regions[0] = { servicesStart - sector, servicesStart };
    Stage(2, hal::test::MakeStackImage(1, 24, 0));

    auto overlaps = upgrade->CheckLayout();

    ASSERT_EQ(1, overlaps.size());
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Area::installArea, overlaps[0].area);
    EXPECT_EQ(hal::PlanRefusal::layoutOverlap, upgrade->MakePlan().refusal);
}

TEST(WirelessCoprocessorUpgradeWbLayoutTest, internal_staging_overlapping_the_install_area_is_reported)
{
    infra::ClockFixture clock;
    hal::FlashStub flash{ 64, sector };
    std::array<hal::CoprocessorImageStagingWb::Slot, 1> slots{ { { 32, 4 } } };
    hal::CoprocessorImageStagingWb staging{ flash, infra::MakeRange(slots) };
    hal::test::FirmwareUpgradeServicesFake fake{ flash, (journalSector + 1) * sector, servicesStart };
    fake.stackStart = 36 * sector;
    hal::test::IntegrityStub integrity;
    hal::WirelessCoprocessorUpgradeWb upgrade{ flash, journalSector, staging, fake, {}, [](hal::WirelessCoprocessorUpgradeWb::Outcome) {} };
    upgrade.Resume(hal::RunningFirmware::wirelessStack);
    clock.ExecuteAllActions();

    auto image = hal::test::MakeServicesImage(1, 2, 0);
    staging.Begin(0, static_cast<uint32_t>(image.size()), []() {});
    clock.ExecuteAllActions();
    staging.Write(infra::MakeRange(image), []() {});
    clock.ExecuteAllActions();
    staging.End(integrity, [](hal::CoprocessorImageCheck) {});
    clock.ExecuteAllActions();

    auto overlaps = upgrade.CheckLayout();

    ASSERT_EQ(1, overlaps.size());
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Area::staging, overlaps[0].area);
    EXPECT_EQ(hal::WirelessCoprocessorUpgradeWb::Overlap::otherArea, overlaps[0].region);
}
