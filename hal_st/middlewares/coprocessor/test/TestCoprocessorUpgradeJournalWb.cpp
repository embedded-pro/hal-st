#include "hal/interfaces/test_doubles/FlashStub.hpp"
#include "hal_st/middlewares/coprocessor/CoprocessorUpgradeJournalWb.hpp"
#include "infra/event/test_helper/EventDispatcherFixture.hpp"
#include "gtest/gtest.h"
#include <algorithm>
#include <optional>

namespace
{
    using Mark = hal::CoprocessorUpgradeJournalWb::Mark;

    class CoprocessorUpgradeJournalWbTest
        : public testing::Test
        , public infra::EventDispatcherFixture
    {
    public:
        CoprocessorUpgradeJournalWbTest()
        {
            plan.steps.push_back({ hal::UpgradeAction::installFirmwareUpgradeServices, 1, { 2, 2, 0 } });
            plan.steps.push_back({ hal::UpgradeAction::deleteWirelessStack, 0, {} });
            plan.steps.push_back({ hal::UpgradeAction::installWirelessStack, 3, { 1, 24, 0 } });
        }

        void Reboot()
        {
            journal.emplace(flash, 1);
            journal->Read([]() {});
            ExecuteAllActions();
        }

        void Commit()
        {
            journal->Commit(plan, []() {});
            ExecuteAllActions();
        }

        void Append(Mark mark, uint32_t value = 0)
        {
            journal->Append(mark, value, []() {});
            ExecuteAllActions();
        }

        hal::FlashStub flash{ 4, 0x1000 };
        hal::UpgradePlan plan;
        std::optional<hal::CoprocessorUpgradeJournalWb> journal{ std::in_place, flash, 1 };
    };
}

TEST_F(CoprocessorUpgradeJournalWbTest, empty_journal_is_not_active)
{
    Reboot();

    EXPECT_FALSE(journal->Active());
}

TEST_F(CoprocessorUpgradeJournalWbTest, committed_plan_survives_a_reset)
{
    Commit();
    Reboot();

    ASSERT_TRUE(journal->Active());
    EXPECT_EQ(plan.steps.size(), journal->Plan().steps.size());
    EXPECT_TRUE(std::equal(plan.steps.begin(), plan.steps.end(), journal->Plan().steps.begin()));
    EXPECT_EQ(0, journal->CurrentStep());
    EXPECT_EQ(Mark::none, journal->LastMark());
}

TEST_F(CoprocessorUpgradeJournalWbTest, progress_survives_a_reset)
{
    Commit();
    Append(Mark::copying, 0x5a000);
    Append(Mark::copied);
    Append(Mark::done);
    Append(Mark::servicesRequested);
    Append(Mark::resetForFirstCommand);
    Append(Mark::retry, 1);
    Append(Mark::issued);
    Reboot();

    EXPECT_EQ(1, journal->CurrentStep());
    EXPECT_EQ(Mark::issued, journal->LastMark());
    EXPECT_EQ(1, journal->Retries());
    EXPECT_FALSE(journal->ResetForFirstCommandDone());
}

TEST_F(CoprocessorUpgradeJournalWbTest, reset_for_first_command_is_remembered)
{
    Commit();
    Append(Mark::resetForFirstCommand);
    Reboot();

    EXPECT_TRUE(journal->ResetForFirstCommandDone());
}

TEST_F(CoprocessorUpgradeJournalWbTest, plan_without_commit_record_is_not_active)
{
    flash.stopAfterWriteSteps = 0;
    journal->Commit(plan, []() {});
    ExecuteAllActions();
    flash.stopAfterWriteSteps = std::nullopt;

    Reboot();

    EXPECT_FALSE(journal->Active());
}

TEST_F(CoprocessorUpgradeJournalWbTest, torn_record_ends_the_journal_and_is_skipped)
{
    Commit();
    Append(Mark::copying, 0x5a000);
    flash.sectors[1][5 * sizeof(uint64_t)] = 0x00;
    Reboot();

    ASSERT_TRUE(journal->Active());
    EXPECT_EQ(Mark::copying, journal->LastMark());

    Append(Mark::copied);
    Reboot();

    EXPECT_EQ(Mark::copied, journal->LastMark());
}

TEST_F(CoprocessorUpgradeJournalWbTest, torn_record_with_intact_magic_keeps_the_progress)
{
    Commit();
    Append(Mark::copying, 0x5a000);
    Append(Mark::copied);
    flash.sectors[1][5 * sizeof(uint64_t) + 3] = 0xff;
    flash.sectors[1][5 * sizeof(uint64_t) + 4] = 0xff;
    Reboot();

    ASSERT_TRUE(journal->Active());
    EXPECT_EQ(Mark::copying, journal->LastMark());

    Append(Mark::copied);
    Reboot();

    EXPECT_EQ(Mark::copied, journal->LastMark());
}

TEST_F(CoprocessorUpgradeJournalWbTest, inconsistent_record_erases_the_journal)
{
    Commit();
    Append(Mark::copying);
    std::copy_n(flash.sectors[1].begin(), sizeof(uint64_t), flash.sectors[1].begin() + 4 * sizeof(uint64_t));
    Reboot();

    EXPECT_FALSE(journal->Active());
    EXPECT_EQ(std::vector<uint8_t>(0x1000, 0xff), flash.sectors[1]);
}

TEST_F(CoprocessorUpgradeJournalWbTest, erase_ends_the_plan)
{
    Commit();
    journal->Erase([]() {});
    ExecuteAllActions();
    Reboot();

    EXPECT_FALSE(journal->Active());
}
