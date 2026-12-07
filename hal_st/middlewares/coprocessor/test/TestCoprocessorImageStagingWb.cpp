#include "hal_st/middlewares/coprocessor/CoprocessorImageStagingWb.hpp"
#include "hal_st/middlewares/coprocessor/test/CoprocessorTestImages.hpp"
#include "infra/event/test_helper/EventDispatcherFixture.hpp"
#include "gtest/gtest.h"
#include <optional>

namespace
{
    class CoprocessorImageStagingWbTest
        : public testing::Test
        , public infra::EventDispatcherFixture
    {
    public:
        void Stage(uint8_t slot, const std::vector<uint8_t>& image, std::size_t chunkSize = 1000)
        {
            staging->Begin(slot, static_cast<uint32_t>(image.size()), []() {});
            ExecuteAllActions();

            for (std::size_t offset = 0; offset < image.size(); offset += chunkSize)
            {
                staging->Write(infra::MakeRange(image.data() + offset, image.data() + std::min(image.size(), offset + chunkSize)), []() {});
                ExecuteAllActions();
            }

            staging->End(integrity, [this](hal::CoprocessorImageCheck check)
                {
                    result = check;
                });
            ExecuteAllActions();
        }

        std::vector<uint8_t> Read(hal::FlashStub& from, uint32_t address, std::size_t size)
        {
            std::vector<uint8_t> data(size);
            from.ReadBuffer(infra::MakeRange(data), address, []() {});
            ExecuteAllActions();
            return data;
        }

        void Reboot()
        {
            staging.emplace(flash, infra::MakeRange(slots));
            staging->Scan([]() {});
            ExecuteAllActions();
        }

        hal::FlashStub flash{ 16, 0x1000 };
        hal::FlashStub internal{ 64, 0x1000 };
        std::array<hal::CoprocessorImageStagingWb::Slot, 2> slots{ { { 0, 8 }, { 8, 8 } } };
        std::optional<hal::CoprocessorImageStagingWb> staging{ std::in_place, flash, infra::MakeRange(slots) };
        hal::test::IntegrityStub integrity;
        std::optional<hal::CoprocessorImageCheck> result;
    };
}

TEST_F(CoprocessorImageStagingWbTest, staged_image_passes_the_check)
{
    auto image = hal::test::MakeStackImage(1, 24, 0, 7001 * 4);
    Stage(1, image, 333);

    ASSERT_TRUE(result);
    EXPECT_EQ(hal::CoprocessorImageError::none, result->error);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), result->footer.version);
    EXPECT_EQ(image, integrity.seen);
    ASSERT_EQ(1, staging->Staged().size());
    EXPECT_EQ(1, staging->Staged()[0].slot);
    EXPECT_EQ(image.size(), staging->Staged()[0].size);
}

TEST_F(CoprocessorImageStagingWbTest, staged_image_is_found_after_a_reset)
{
    Stage(0, hal::test::MakeServicesImage(1, 2, 0));
    Stage(1, hal::test::MakeStackImage(1, 24, 0));
    Reboot();

    ASSERT_EQ(2, staging->Staged().size());
    EXPECT_EQ(hal::CoprocessorImageType::firmwareUpgradeServices, staging->Staged()[0].footer.type);
    EXPECT_EQ(hal::CoprocessorImageType::wirelessStack, staging->Staged()[1].footer.type);
}

TEST_F(CoprocessorImageStagingWbTest, image_that_fails_the_application_check_is_not_staged)
{
    integrity.pass = false;
    Stage(0, hal::test::MakeStackImage(1, 24, 0));

    EXPECT_EQ(hal::CoprocessorImageError::integrityFailed, result->error);
    EXPECT_TRUE(staging->Staged().empty());

    Reboot();
    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, image_without_known_footer_is_not_staged)
{
    Stage(0, std::vector<uint8_t>(4000, 0x12));

    EXPECT_EQ(hal::CoprocessorImageError::typeUnknown, result->error);
    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, interrupted_staging_is_not_staged)
{
    auto image = hal::test::MakeStackImage(1, 24, 0);
    staging->Begin(0, static_cast<uint32_t>(image.size()), []() {});
    ExecuteAllActions();
    staging->Write(infra::MakeRange(image), []() {});
    ExecuteAllActions();

    Reboot();

    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, torn_descriptor_is_not_staged)
{
    Stage(0, hal::test::MakeStackImage(1, 24, 0));
    std::fill(flash.sectors[0].begin() + 8, flash.sectors[0].begin() + 16, 0xff);
    Reboot();

    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, image_changed_in_flash_is_not_staged_after_a_reset)
{
    Stage(0, hal::test::MakeStackImage(1, 24, 0));
    flash.sectors[0][100] ^= 0x01;
    Reboot();

    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, restaging_a_slot_replaces_its_image)
{
    Stage(0, hal::test::MakeStackImage(1, 23, 0));
    Stage(0, hal::test::MakeStackImage(1, 24, 0));

    ASSERT_EQ(1, staging->Staged().size());
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), staging->Staged()[0].footer.version);
}

TEST_F(CoprocessorImageStagingWbTest, discard_removes_the_image)
{
    Stage(0, hal::test::MakeStackImage(1, 24, 0));
    staging->Discard(0, []() {});
    ExecuteAllActions();
    Reboot();

    EXPECT_TRUE(staging->Staged().empty());
}

TEST_F(CoprocessorImageStagingWbTest, discard_erases_the_whole_slot_so_no_footer_remains)
{
    Stage(0, hal::test::MakeStackImage(1, 24, 0, 7001 * 4));
    Stage(1, hal::test::MakeStackImage(1, 23, 0));
    staging->Discard(0, []() {});
    ExecuteAllActions();

    EXPECT_EQ(std::vector<uint8_t>(8 * 0x1000, 0xff), Read(flash, 0, 8 * 0x1000));
    EXPECT_NE(std::vector<uint8_t>(0x1000, 0xff), Read(flash, 8 * 0x1000, 0x1000));
}

TEST(CoprocessorImageStagingWbSlotsTest, overlapping_slots_are_rejected)
{
    hal::FlashStub flash{ 16, 0x1000 };
    std::array<hal::CoprocessorImageStagingWb::Slot, 2> slots{ { { 0, 8 }, { 7, 8 } } };

    EXPECT_DEATH(hal::CoprocessorImageStagingWb(flash, infra::MakeRange(slots)), "");
}

TEST_F(CoprocessorImageStagingWbTest, copy_writes_the_image_and_reads_it_back)
{
    auto image = hal::test::MakeServicesImage(2, 2, 0, 6002 * 2);
    Stage(0, image);
    std::optional<bool> copied;

    staging->CopyTo(0, internal, 0x20000, [&copied](bool success)
        {
            copied = success;
        });
    ExecuteAllActions();

    EXPECT_EQ(true, copied);
    EXPECT_EQ(image, Read(internal, 0x20000, image.size()));
}

TEST_F(CoprocessorImageStagingWbTest, copy_fails_when_the_staged_image_changed)
{
    Stage(0, hal::test::MakeServicesImage(2, 2, 0));
    flash.sectors[0][100] ^= 0x01;
    std::optional<bool> copied;

    staging->CopyTo(0, internal, 0x20000, [&copied](bool success)
        {
            copied = success;
        });
    ExecuteAllActions();

    EXPECT_EQ(false, copied);
}

TEST_F(CoprocessorImageStagingWbTest, copy_of_empty_slot_fails)
{
    std::optional<bool> copied;

    staging->CopyTo(1, internal, 0x20000, [&copied](bool success)
        {
            copied = success;
        });
    ExecuteAllActions();

    EXPECT_EQ(false, copied);
}
