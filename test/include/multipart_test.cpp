// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "multipart_parser.hpp"

// Nvidia code starts here
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
// Nvidia code ends here
#include <vector>

#include <gtest/gtest.h>

namespace
{
using ::testing::Test;

class MultipartTest : public Test
{
  public:
    // Nvidia code starts here
    MultipartParser parser{0};
    // Nvidia code ends here
};

// Nvidia code starts here
constexpr std::string_view goodMultipartParserBody =
    "-----------------------------d74496d66958873e\r\n"
    "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
    "111111111111111111111111112222222222222222222222222222222\r\n"
    "-----------------------------d74496d66958873e\r\n"
    "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
    "{\r\n-----------------------------d74496d66958873e123456\r\n"
    "-----------------------------d74496d66958873e\r\n"
    "Content-Disposition: form-data; name=\"Test3\"\r\n\r\n"
    "{\r\n--------d74496d6695887}\r\n"
    "-----------------------------d74496d66958873e--\r\n";

// Nvidia code ends here
TEST_F(MultipartTest, TestGoodMultipartParser)
{
    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     // Nvidia code starts here
                     goodMultipartParserBody);
    // Nvidia code ends here
    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary,
              "\r\n-----------------------------d74496d66958873e");
    EXPECT_EQ(parser.mime_fields.size(), 3);

    EXPECT_EQ(parser.mime_fields[0].fields["Content-Disposition"],
              "form-data; name=\"Test1\"");
    EXPECT_EQ(parser.mime_fields[0].content,
              "111111111111111111111111112222222222222222222222222222222");

    EXPECT_EQ(parser.mime_fields[1].fields["Content-Disposition"],
              "form-data; name=\"Test2\"");
    EXPECT_EQ(parser.mime_fields[1].content,
              "{\r\n-----------------------------d74496d66958873e123456");
    EXPECT_EQ(parser.mime_fields[2].fields["Content-Disposition"],
              "form-data; name=\"Test3\"");
    EXPECT_EQ(parser.mime_fields[2].content, "{\r\n--------d74496d6695887}");
}

// Nvidia code starts here
TEST(MultipartTestChunked, TestGoodMultipartParserChunked)
{
    for (size_t chunkSize : {1UZ, 2UZ, 4UZ, goodMultipartParserBody.size()})
    {
        MultipartParser parser(goodMultipartParserBody.size());

        EXPECT_EQ(
            parser.start(
                "multipart/form-data; boundary=---------------------------d74496d66958873e"),
            ParserError::PARSER_SUCCESS);

        std::string_view remaining = goodMultipartParserBody;
        while (!remaining.empty())
        {
            std::string_view chunk = remaining.substr(0, chunkSize);
            remaining.remove_prefix(chunk.size());
            ASSERT_EQ(parser.parsePart(chunk), ParserError::PARSER_SUCCESS);
        }

        EXPECT_EQ(parser.finish(), ParserError::PARSER_SUCCESS);

        EXPECT_EQ(parser.boundary,
                  "\r\n-----------------------------d74496d66958873e");
        EXPECT_EQ(parser.mime_fields.size(), 3);

        EXPECT_EQ(parser.mime_fields[0].fields["Content-Disposition"],
                  "form-data; name=\"Test1\"");

        EXPECT_EQ(parser.mime_fields[0].content,
                  "111111111111111111111111112222222222222222222222222222222");

        EXPECT_EQ(parser.mime_fields[1].fields["Content-Disposition"],
                  "form-data; name=\"Test2\"");

        EXPECT_EQ(parser.mime_fields[1].content,
                  "{\r\n-----------------------------d74496d66958873e123456");
        EXPECT_EQ(parser.mime_fields[2].fields["Content-Disposition"],
                  "form-data; name=\"Test3\"");
        EXPECT_EQ(parser.mime_fields[2].content,
                  "{\r\n--------d74496d6695887}");
    }
}

// Nvidia code ends here
TEST_F(MultipartTest, TestBadMultipartParser1)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "1234567890\r\n"
        "-----------------------------d74496d66958873e\r-\r\n";

    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body);

    EXPECT_EQ(rc, ParserError::ERROR_UNEXPECTED_END_OF_INPUT);
}

TEST_F(MultipartTest, TestBadMultipartParser2)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "abcd\r\n"
        "-----------------------------d74496d66958873e-\r\n";

    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body);

    EXPECT_EQ(rc, ParserError::ERROR_UNEXPECTED_END_OF_INPUT);
}

TEST_F(MultipartTest, TestErrorBoundaryFormat)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "{\"Key1\": 11223333333333333333333333333333333333333333}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary+=-----------------------------d74496d66958873e",
                     body),
        ParserError::ERROR_BOUNDARY_FORMAT);
}

TEST_F(MultipartTest, TestErrorBoundaryCR)
{
    std::string_view body =
        "-----------------------------d74496d66958873e"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        // Nvidia code starts here
        ParserError::ERROR_BOUNDARY_FORMAT);
    // Nvidia code ends here
}

TEST_F(MultipartTest, TestErrorBoundaryLF)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        // Nvidia code starts here
        ParserError::ERROR_BOUNDARY_FORMAT);
    // Nvidia code ends here
}

TEST_F(MultipartTest, TestErrorBoundaryData)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d7449sd6d66958873e",
                     body),
        // Nvidia code starts here
        ParserError::ERROR_BOUNDARY_FORMAT);
    // Nvidia code ends here
}

TEST_F(MultipartTest, TestErrorEmptyHeader)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        ": form-data; name=\"Test1\"\r\n"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        ParserError::ERROR_EMPTY_HEADER);
}

TEST_F(MultipartTest, TestErrorHeaderName)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-!!Disposition: form-data; name=\"Test1\"\r\n"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        ParserError::ERROR_HEADER_NAME);
}

TEST_F(MultipartTest, TestErrorHeaderValue)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        ParserError::ERROR_HEADER_VALUE);
}

TEST_F(MultipartTest, TestErrorHeaderEnding)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r"
        "{\"Key1\": 112233}\r\n"
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "123456\r\n"
        "-----------------------------d74496d66958873e--\r\n";

    EXPECT_EQ(
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body),
        ParserError::ERROR_HEADER_ENDING);
}

TEST_F(MultipartTest, TestGoodMultipartParserMultipleHeaders)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n"
        "Other-Header: value=\"v1\"\r\n"
        "\r\n"
        "Data1\r\n"
        "-----------------------------d74496d66958873e--";

    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body);
    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary,
              "\r\n-----------------------------d74496d66958873e");
    ASSERT_EQ(parser.mime_fields.size(), 1);

    EXPECT_EQ(parser.mime_fields[0].fields["Content-Disposition"],
              "form-data; name=\"Test1\"");
    EXPECT_EQ(parser.mime_fields[0].fields["Other-Header"], "value=\"v1\"");
    EXPECT_EQ(parser.mime_fields[0].content, "Data1");
}

TEST_F(MultipartTest, TestErrorHeaderWithoutColon)
{
    std::string_view body =
        "----end\r\n"
        "abc\r\n"
        "\r\n"
        "Data1\r\n"
        "----end--\r\n";

    ParserError rc = parser.parse("multipart/form-data; "
                                  "boundary=--end",
                                  body);

    EXPECT_EQ(rc, ParserError::ERROR_UNEXPECTED_END_OF_HEADER);
}

TEST_F(MultipartTest, TestUnknownHeaderIsCorrectlyParsed)
{
    std::string_view body =
        "----end\r\n"
        "t-DiPpcccc:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccgcccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccaaaaaa\r\n"
        "\r\n"
        "Data1\r\n"
        "----end--\r\n";

    ParserError rc = parser.parse("multipart/form-data; "
                                  "boundary=--end",
                                  body);

    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary, "\r\n----end");
    ASSERT_EQ(parser.mime_fields.size(), 1);

    EXPECT_EQ(
        parser.mime_fields[0].fields["t-DiPpcccc"],
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccgcccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccaaaaaa");
    EXPECT_EQ(parser.mime_fields[0].content, "Data1");
}

TEST_F(MultipartTest, TestErrorMissingSeparatorBetweenMimeFieldsAndData)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "t-DiPpcccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccgcccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccaaaaaa\r\n"
        "Data1"
        "-----------------------------d74496d66958873e--";

    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body);

    EXPECT_EQ(rc, ParserError::ERROR_UNEXPECTED_END_OF_HEADER);
}

TEST_F(MultipartTest, TestDataWithoutMimeFields)
{
    std::string_view body =
        "-----------------------------d74496d66958873e\r\n"
        "\r\n"
        "Data1\r\n"
        "-----------------------------d74496d66958873e--";

    ParserError rc =
        parser.parse("multipart/form-data; "
                     "boundary=---------------------------d74496d66958873e",
                     body);

    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary,
              "\r\n-----------------------------d74496d66958873e");
    ASSERT_EQ(parser.mime_fields.size(), 1);

    EXPECT_EQ(std::distance(parser.mime_fields[0].fields.begin(),
                            parser.mime_fields[0].fields.end()),
              0);
    EXPECT_EQ(parser.mime_fields[0].content, "Data1");
}

TEST_F(MultipartTest, TestErrorMissingFinalBoundry)
{
    std::string_view body =
        "----XX\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n"
        "t-DiPpccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccAAAAAAAAAAAAAAABCDz\r\n"
        "\335\r\n\r\n";

    ParserError rc = parser.parse("multipart/form-data; boundary=--XX", body);

    EXPECT_EQ(rc, ParserError::ERROR_UNEXPECTED_END_OF_INPUT);
}

TEST_F(MultipartTest, TestErrorOnDataAfterFinalBoundary)
{
    std::string_view body =
        "----XX\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "Data1\r\n"
        "----XX--\r\n"
        "\r"; // This is one character beyond what's allowed

    ParserError rc = parser.parse("multipart/form-data; boundary=--XX", body);

    ASSERT_EQ(rc, ParserError::ERROR_DATA_AFTER_FINAL_BOUNDARY);

    EXPECT_EQ(parser.boundary, "\r\n----XX");
}

TEST_F(MultipartTest, TestFinalBoundaryIsCorrectlyRecognized)
{
    std::string_view body =
        "----XX\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "Data1\r\n"
        "----XX-abc-\r\n"
        "StillData1\r\n"
        "----XX--\r\n";

    ParserError rc = parser.parse("multipart/form-data; boundary=--XX", body);

    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary, "\r\n----XX");
    EXPECT_EQ(parser.mime_fields.size(), 1);

    EXPECT_EQ(parser.mime_fields[0].fields["Content-Disposition"],
              "form-data; name=\"Test1\"");
    EXPECT_EQ(parser.mime_fields[0].content,
              "Data1\r\n"
              "----XX-abc-\r\n"
              "StillData1");
}

// Nvidia code starts here
TEST_F(MultipartTest, callbacksAreCalledCorrectly)
{
    std::string_view body =
        "----XX\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n"
        "Data1\r\n"
        "----XX-abc-\r\n"
        "StillData1\r\n"
        "----XX--\r\n";

    bool headersCompleteCalled = false;
    std::string dataStringOut;
    bool sectionCompleteCalled = false;
    bool parseCompleteCalled = false;

    MultipartParserStreamingCallbacks callbacks;
    callbacks.onHeadersComplete =
        [&headersCompleteCalled](const boost::beast::http::fields& fields,
                                 size_t /*remainingBodyLength*/) {
            EXPECT_EQ(fields["Content-Disposition"],
                      "form-data; name=\"Test1\"");
            headersCompleteCalled = true;
        };
    callbacks.onDataAvailable = [&dataStringOut](std::string_view data) {
        dataStringOut += data;
    };
    callbacks.onSectionComplete = [&sectionCompleteCalled]() {
        sectionCompleteCalled = true;
    };
    callbacks.onParseComplete = [&parseCompleteCalled]() {
        parseCompleteCalled = true;
    };
    parser.callbacks = std::move(callbacks);

    ParserError rc = parser.parse("multipart/form-data; boundary=--XX", body);

    ASSERT_EQ(rc, ParserError::PARSER_SUCCESS);

    EXPECT_EQ(parser.boundary, "\r\n----XX");
    EXPECT_TRUE(headersCompleteCalled);
    EXPECT_TRUE(sectionCompleteCalled);
    EXPECT_TRUE(parseCompleteCalled);

    EXPECT_EQ(dataStringOut, "Data1\r\n"
                             "----XX-abc-\r\n"
                             "StillData1");

    EXPECT_EQ(parser.mime_fields[0].fields["Content-Disposition"],
              "form-data; name=\"Test1\"");
    EXPECT_EQ(parser.mime_fields[0].content, "");
}

TEST(MultipartTestChunked, streamedDataMatchesForAnyChunkSize)
{
    std::string data1;
    std::string data2;
    for (size_t i = 0; i < 1000; i++)
    {
        data1 += std::to_string(i);
        data2 += "\r\n----XX-\r\n----X\r\n----XX" + std::to_string(i);
    }
    const std::string body =
        "----XX\r\n"
        "Content-Disposition: form-data; name=\"Test1\"\r\n\r\n" +
        data1 +
        "\r\n----XX\r\n"
        "Content-Disposition: form-data; name=\"Test2\"\r\n\r\n" +
        data2 + "\r\n----XX--\r\n";

    for (size_t chunkSize : {1UZ, 7UZ, 4096UZ, 8192UZ, body.size()})
    {
        std::vector<std::string> parts;
        std::vector<size_t> remainingLengths;
        MultipartParserStreamingCallbacks callbacks;
        callbacks.onHeadersComplete =
            [&parts, &remainingLengths](const boost::beast::http::fields&,
                                        size_t remainingBodyLength) {
                parts.emplace_back();
                remainingLengths.push_back(remainingBodyLength);
            };
        callbacks.onDataAvailable = [&parts](std::string_view data) {
            parts.back() += data;
        };
        MultipartParser parser(body.size());
        parser.callbacks = std::move(callbacks);
        ASSERT_EQ(parser.start("multipart/form-data; boundary=--XX"),
                  ParserError::PARSER_SUCCESS);

        std::string_view remaining = body;
        while (!remaining.empty())
        {
            std::string_view chunk = remaining.substr(0, chunkSize);
            remaining.remove_prefix(chunk.size());
            ASSERT_EQ(parser.parsePart(chunk), ParserError::PARSER_SUCCESS);
        }
        EXPECT_EQ(parser.finish(), ParserError::PARSER_SUCCESS);

        ASSERT_EQ(parts.size(), 2U);
        EXPECT_EQ(parts[0], data1);
        EXPECT_EQ(parts[1], data2);
        EXPECT_EQ(remainingLengths[1], data2.size());
    }
}

// Nvidia code ends here
} // namespace
