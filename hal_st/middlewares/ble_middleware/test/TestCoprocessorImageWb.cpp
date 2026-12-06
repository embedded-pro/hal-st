#include "hal_st/middlewares/ble_middleware/CoprocessorImageWb.hpp"
#include "hal_st/middlewares/ble_middleware/test/CoprocessorTestImages.hpp"
#include "gtest/gtest.h"
#include <array>

namespace
{
    // The last 108 bytes of stm32wb5x_BLE_Stack_full_fw.bin v1.24.0 (129460 bytes)
    constexpr std::array<uint8_t, 108> fullStackTrailer{ 0x56, 0x28, 0x21, 0x6b, 0xcd, 0x04, 0x01, 0x04, 0xcd, 0xab, 0xcd, 0xab, 0x20, 0x02, 0x0a, 0x0f, 0x03, 0x00, 0x18, 0x01, 0x99, 0x8b,
        0x0c, 0xb1, 0x67, 0x77, 0x8d, 0xc2, 0xfe, 0x8d, 0xb8, 0xde, 0x40, 0x3f, 0x9b, 0x55, 0x36, 0x88, 0x35, 0xb8, 0xcd, 0x68, 0x53, 0x96, 0x4a, 0x48, 0xdf, 0x2d, 0x08, 0xbc, 0x58, 0x16,
        0x5f, 0x26, 0xcb, 0x10, 0x45, 0xf4, 0xd9, 0xaf, 0xde, 0x13, 0xa9, 0xbf, 0x55, 0x32, 0xe4, 0x05, 0xde, 0xf6, 0x1c, 0x56, 0x9f, 0xf6, 0x4a, 0x73, 0x4c, 0xe4, 0x2c, 0x74, 0xf4, 0x80,
        0x53, 0xd3, 0x16, 0xbc, 0x1b, 0x32, 0x34, 0x12, 0x34, 0x12, 0xcd, 0xab, 0xcd, 0xab, 0x40, 0x57, 0xff, 0xff, 0x45, 0x00, 0x11, 0x22, 0x5e, 0x2c, 0xa1, 0xd3 };

    hal::CoprocessorImageCheck Parse(const std::vector<uint8_t>& image)
    {
        auto size = std::min(image.size(), hal::coprocessorImageTrailerSize);
        return hal::ParseCoprocessorImageTrailer(infra::MakeRange(image.data() + image.size() - size, image.data() + image.size()), static_cast<uint32_t>(image.size()));
    }
}

TEST(CoprocessorImageWbTest, parses_footer_of_st_stack_image)
{
    auto check = hal::ParseCoprocessorImageTrailer(infra::MakeRange(fullStackTrailer), 129460);

    EXPECT_EQ(hal::CoprocessorImageError::none, check.error);
    EXPECT_EQ(hal::CoprocessorImageType::wirelessStack, check.footer.type);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), check.footer.version);
    EXPECT_TRUE(check.footer.pairingDataMigration);
    EXPECT_EQ(4, check.footer.nvmSections);
}

TEST(CoprocessorImageWbTest, parses_services_image)
{
    auto check = Parse(hal::test::MakeServicesImage(2, 2, 0));

    EXPECT_EQ(hal::CoprocessorImageError::none, check.error);
    EXPECT_EQ(hal::CoprocessorImageType::firmwareUpgradeServices, check.footer.type);
    EXPECT_EQ((hal::CoprocessorVersion{ 2, 2, 0 }), check.footer.version);
}

TEST(CoprocessorImageWbTest, services_1_2_0_carry_any_version)
{
    auto check = Parse(hal::test::MakeServicesImage(1, 2, 0));

    EXPECT_EQ((hal::CoprocessorVersion{ 1, 2, 0 }), check.footer.version);
}

TEST(CoprocessorImageWbTest, parses_legacy_stack_image)
{
    auto check = Parse(hal::test::MakeImage(hal::test::wirelessStackLegacyMagic, hal::test::Version(1, 13, 3), 1000));

    EXPECT_EQ(hal::CoprocessorImageError::none, check.error);
    EXPECT_EQ(hal::CoprocessorImageType::wirelessStack, check.footer.type);
    EXPECT_FALSE(check.footer.pairingDataMigration);
}

TEST(CoprocessorImageWbTest, skips_customer_signature)
{
    auto image = hal::test::MakeStackImage(1, 24, 0, 1000);
    hal::test::AppendSignature(image, hal::test::customerSignatureMagic, 0);

    auto check = Parse(image);

    EXPECT_EQ(hal::CoprocessorImageError::none, check.error);
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), check.footer.version);
}

TEST(CoprocessorImageWbTest, rejects_size_not_multiple_of_four)
{
    auto image = hal::test::MakeStackImage(1, 24, 0, 1000);
    image.push_back(0);

    EXPECT_EQ(hal::CoprocessorImageError::sizeInvalid, hal::ParseCoprocessorImageTrailer(infra::MakeRange(image.data(), image.data() + 4), static_cast<uint32_t>(image.size())).error);
}

TEST(CoprocessorImageWbTest, rejects_unknown_magic)
{
    EXPECT_EQ(hal::CoprocessorImageError::typeUnknown, Parse(hal::test::MakeImage(0x42769811, 0, 1000)).error);
}

TEST(CoprocessorImageWbTest, rejects_image_without_footer)
{
    std::vector<uint8_t> image(16, 0);

    EXPECT_EQ(hal::CoprocessorImageError::sizeInvalid, Parse(image).error);
}

TEST(CoprocessorImageWbTest, rejects_signature_size_that_does_not_chain)
{
    std::vector<uint8_t> image(40, 0);
    for (uint32_t word : { 0u, 0u, 0xffff57f0u, 0u, hal::test::stSignatureMagic })
        hal::test::AppendWord(image, word);

    EXPECT_EQ(hal::CoprocessorImageError::footerNotFound, Parse(image).error);
}
