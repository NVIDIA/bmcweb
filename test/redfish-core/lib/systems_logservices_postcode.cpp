// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors

#include "async_resp.hpp"
#include "systems_logservices_postcodes.hpp"

#include <boost/container/flat_map.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(LogServicesPostCodeParse, PostCodeParse)
{
    uint64_t currentValue = 0;
    uint16_t index = 0;
    EXPECT_TRUE(parsePostCode("B1-2", currentValue, index));
    EXPECT_EQ(currentValue, 2);
    EXPECT_EQ(index, 1);
    EXPECT_TRUE(parsePostCode("B200-300", currentValue, index));
    EXPECT_EQ(currentValue, 300);
    EXPECT_EQ(index, 200);

    EXPECT_FALSE(parsePostCode("", currentValue, index));
    EXPECT_FALSE(parsePostCode("B", currentValue, index));
    EXPECT_FALSE(parsePostCode("B1", currentValue, index));
    EXPECT_FALSE(parsePostCode("B1-", currentValue, index));
    EXPECT_FALSE(parsePostCode("B1A-2", currentValue, index));
    EXPECT_FALSE(parsePostCode("B1A-2", currentValue, index));
    EXPECT_FALSE(parsePostCode("B1A-2z", currentValue, index));
    // Uint16_t max + 1
    EXPECT_FALSE(parsePostCode("B65536-1", currentValue, index));

    // Uint64_t max + 1
    EXPECT_FALSE(parsePostCode("B1-18446744073709551616", currentValue, index));

    // Negative numbers
    EXPECT_FALSE(parsePostCode("B-1-2", currentValue, index));
    EXPECT_FALSE(parsePostCode("B-1--2", currentValue, index));
}

using PostCodeMap = boost::container::flat_map<
    uint64_t, std::tuple<std::vector<uint8_t>, std::vector<uint8_t>>>;

PostCodeMap postCodes(uint64_t firstUs, size_t count)
{
    PostCodeMap codes;
    for (size_t i = 0; i < count; i++)
    {
        std::vector<uint8_t> extra;
        if (i % 3 == 1)
        {
            extra = {0x12, 0x34};
        }
        codes.emplace(
            firstUs + (i * 1250),
            std::make_tuple(std::vector<uint8_t>{static_cast<uint8_t>(i), 0xAB},
                            std::move(extra)));
    }
    return codes;
}

struct Boot
{
    uint16_t index;
    PostCodeMap codes;
    uint64_t skip;
    uint64_t top;
};

// The collection as the handler fills it, sent as completeResponseFields()
// sends the tree, or as the text path sends it.
std::string collection(const std::vector<Boot>& boots, bool asText,
                       bool backToTree = false)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    nlohmann::json& json = asyncResp->res.jsonValue;
    json["@odata.type"] = "#LogEntryCollection.LogEntryCollection";
    json["@odata.id"] =
        "/redfish/v1/Systems/system/LogServices/PostCodes/Entries";
    json["Name"] = "BIOS POST Code Log Entries";
    json["Description"] = "Collection of POST Code Log Entries";
    json["Members"] = nlohmann::json::array();
    json["Members@odata.count"] = 0;
    PostCodeText text;
    uint64_t count = 0;
    for (const Boot& boot : boots)
    {
        fillPostCodeEntry(asyncResp, boot.codes, boot.index, 0, boot.skip,
                          boot.top, asText ? &text : nullptr);
        count += boot.codes.size();
        json["Members@odata.count"] = count;
    }
    json["Members@odata.nextLink"] =
        "/redfish/v1/Systems/system/LogServices/PostCodes/Entries?$skip=1000";
    if (!asText)
    {
        return json.dump(2, ' ', true,
                         nlohmann::json::error_handler_t::replace);
    }
    if (backToTree)
    {
        postCodeTextToTree(asyncResp->res, &text);
        return json.dump(2, ' ', true,
                         nlohmann::json::error_handler_t::replace);
    }
    writePostCodeText(asyncResp->res, &text);
    EXPECT_TRUE(asyncResp->res.jsonValue.empty());
    return *asyncResp->res.body();
}

TEST(PostCodeCollectionText, NoEntriesIsSameAsTree)
{
    std::vector<Boot> boots;
    EXPECT_EQ(collection(boots, true), collection(boots, false));
}

TEST(PostCodeCollectionText, OneBootIsSameAsTree)
{
    std::vector<Boot> boots{{1, postCodes(1700000000000000, 12), 0, 1000}};
    std::string text = collection(boots, true);
    EXPECT_EQ(text, collection(boots, false));
    EXPECT_NE(text.find("\"Id\": \"B1-12\""), std::string::npos);
    EXPECT_NE(text.find("/attachment\""), std::string::npos);
    EXPECT_EQ(text.find("error"), std::string::npos);
}

TEST(PostCodeCollectionText, BootsInOrderAreSameAsTree)
{
    // Ids B1-1..B1-12 then B2-..., in the order the boots are read.
    std::vector<Boot> boots{{1, postCodes(1700000000000000, 12), 0, 12},
                            {2, postCodes(1600000000000000, 25), 0, 25},
                            {3, postCodes(1500000000000000, 3), 0, 3}};
    EXPECT_EQ(collection(boots, true), collection(boots, false));
}

TEST(PostCodeCollectionText, SkipAndTopAreSameAsTree)
{
    std::vector<Boot> boots{{1, postCodes(1700000000000000, 12), 5, 9},
                            {2, postCodes(1600000000000000, 25), 0, 0}};
    EXPECT_EQ(collection(boots, true), collection(boots, false));
}

TEST(PostCodeCollectionText, BackToTreeIsSameAsTree)
{
    std::vector<Boot> boots{{1, postCodes(1700000000000000, 12), 0, 12},
                            {2, postCodes(1600000000000000, 7), 0, 7}};
    EXPECT_EQ(collection(boots, true, true), collection(boots, false));
}

TEST(PostCodeCollectionText, ManyEntriesOverSeveralBlocksAreSameAsTree)
{
    // ~400 B per entry: 900 entries fill several 64 KiB blocks.
    std::vector<Boot> boots{{1, postCodes(1700000000000000, 500), 0, 500},
                            {2, postCodes(1600000000000000, 400), 0, 400}};
    EXPECT_EQ(collection(boots, true), collection(boots, false));
    EXPECT_EQ(collection(boots, true, true), collection(boots, false));
}

} // namespace
} // namespace redfish
