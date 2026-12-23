// Chat text rules: cleaning untrusted text, the word filter, the rate limit.

#include "core/Paths.h"
#include "game/Chat.h"
#include "net/Messages.h"

#include <doctest/doctest.h>

#include <string>

using namespace tg;
using namespace tg::game;

TEST_CASE("Chat text is cleaned before it goes anywhere")
{
    const auto clean = [](std::string_view s) { return cleanText(s, net::kMaxChatLength, net::kMaxChatBytes); };
    CHECK(clean("hello") == "hello");
    CHECK(clean("  lots   of\tspace \n ") == "lots of space");
    CHECK(clean("\x1b[31mred\x07") == "[31mred");                       // control characters
    CHECK(clean("in\xe2\x80\x8bvis\xe2\x80\x8dible") == "invisible");     // zero-width space and joiner
    CHECK(clean("\xe2\x80\xaeoverride\xe2\x80\xac") == "override");       // bidi override
    CHECK(clean("\xef\xbb\xbf" "bom\xc2\xad") == "bom");                  // byte-order mark, soft hyphen
    CHECK(clean("wide\xe3\x80\x80space\xc2\xa0nbsp") == "wide space nbsp"); // other spaces
    CHECK(clean("caf\xc3\xa9 \xe2\x9c\x93") == "caf\xc3\xa9 \xe2\x9c\x93"); // real characters stay
    CHECK(clean("bad\xff\xfe" "bytes\xc0\xaf") == "badbytes");             // invalid and overlong
    CHECK(clean("\xed\xa0\x80surrogate") == "surrogate");
    // No towers of combining accents: two at most.
    CHECK(clean("a\xcc\x81\xcc\x82\xcc\x83\xcc\x84") == "a\xcc\x81\xcc\x82");
    // Caps never split a character.
    CHECK(cleanText("abcdef", 3, 100) == "abc");
    CHECK(cleanText("\xc3\xa9\xc3\xa9\xc3\xa9", 10, 5) == "\xc3\xa9\xc3\xa9");
    CHECK(clean(std::string(1000, 'x')).size() == net::kMaxChatLength);
    CHECK(clean(" \t\xe2\x80\x8b ").empty());

    CHECK(sameName("Bot 1", "bot 1"));
    CHECK_FALSE(sameName("Bot 1", "Bot 12"));
}

TEST_CASE("The chat filter masks words and their disguises, not innocent words")
{
    ChatFilter f;
    f.addWord("bad");
    f.addWord("worse*");
    f.addWord("ass");
    const auto masked = [&](std::string_view s) { return f.apply(s).text; };

    CHECK(masked("this is bad") == "this is ***");
    CHECK(masked("BAD!") == "***!");
    CHECK(masked("b4d and 8@d") == "*** and ***");                  // look-alike digits and symbols
    CHECK(masked("baaaad") == "******");                            // repeated letters
    CHECK(masked("b a d") == "* * *");                              // spelled out
    CHECK(masked("b.a.d") == "*****");
    CHECK(masked("b\xc3\xa1" "d") == "***");                        // accents
    CHECK(masked("b\xd0\xb0" "d") == "***");                        // Cyrillic a
    CHECK(masked("\xef\xbd\x82\xef\xbd\x81\xef\xbd\x84") == "***"); // fullwidth
    CHECK(masked("worse worsening") == "***** *********");          // prefix words
    // Innocent words are left alone.
    CHECK(masked("badge abad badly") == "badge abad badly");
    CHECK(masked("class assassin bass") == "class assassin bass");
    CHECK(masked("it's hit") == "it's hit");
    CHECK(masked("a sad story") == "a sad story");
    CHECK(masked("hi! bad") == "hi! ***");                          // '!' after a word is punctuation
    CHECK(masked("as") == "as");                                    // fewer letters than the word
    CHECK_FALSE(f.apply("nothing here").filtered);
    CHECK(f.apply("so bad").filtered);

    // The shipped list loads.
    const auto dir = findDataDir();
    REQUIRE(dir);
    ChatFilter shipped;
    std::string error;
    REQUIRE_MESSAGE(shipped.load(*dir / "chat" / "filter.json", &error), error);
    CHECK(shipped.wordCount() > 10);
    CHECK(shipped.apply("what the f u c k").filtered);
    CHECK_FALSE(shipped.apply("nice shot, well played").filtered);
}

TEST_CASE("Chat is rate limited per player")
{
    RateLimiter limit(3, 60);
    CHECK(limit.take(100));
    CHECK(limit.take(100));
    CHECK(limit.take(100));
    CHECK_FALSE(limit.take(100)); // the burst is spent
    CHECK_FALSE(limit.take(159));
    CHECK(limit.take(160)); // one more a second later
    CHECK_FALSE(limit.take(160));
    CHECK(limit.take(1000)); // and the bucket refills, to the burst only
    CHECK(limit.take(1000));
    CHECK(limit.take(1000));
    CHECK_FALSE(limit.take(1000));
}

TEST_CASE("Chat messages round-trip")
{
    net::ChatSend send{net::ChatChannel::Direct, "Bot 1", "hello there"};
    const auto sendBack = net::decodeChatSend(net::encode(send));
    REQUIRE(sendBack);
    CHECK(*sendBack == send);
    // Clients can't send system lines.
    auto bytes = net::encode(send);
    bytes[1] = static_cast<std::uint8_t>(net::ChatChannel::System);
    CHECK_FALSE(net::decodeChatSend(bytes));

    net::ChatMessage msg;
    msg.channel = net::ChatChannel::Team;
    msg.fromClient = 7;
    msg.from = "Ann";
    msg.team = 1;
    msg.text = "go go go";
    msg.filtered = true;
    const auto encoded = net::encode(msg);
    const auto back = net::decodeChatMessage(encoded);
    REQUIRE(back);
    CHECK(*back == msg);
    CHECK_FALSE(net::decodeChatMessage(std::span(encoded).first(encoded.size() - 1)));
}
