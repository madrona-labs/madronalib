// madronalib: a C++ framework for DSP applications.
// Copyright (c) 2026 Madrona Labs LLC. http://www.madronalabs.com
// Distributed under the MIT license: http://madrona-labs.mit-license.org/

// a unit test made using the Catch framework in catch.hpp / tests.cpp.

#include "catch.hpp"
#include "madronalib.h"
#include "MLTestUtils.h"

using namespace ml;


TEST_CASE("madronalib/core/text", "[text]")
{
  const char* kobayashi("\xE5\xB0\x8F\xE6\x9E\x97\x20\xE5\xB0\x8A");

  TextFragment t0("/////");
  TextFragment t1("a/");
  TextFragment t2("////a/b");
  TextFragment t3("a/b/c/////");
  TextFragment t4("hello/world/get//segments");
  TextFragment t5("///hello/world/get///", kobayashi, "/segments");

  std::vector< TextFragment > tv{t0, t1, t2, t3, t4, t5};
  

  for(int i=0; i<100; ++i)
  {
    auto t = textUtils::naturalNumberToText(i);
    auto i2 = textUtils::textToNaturalNumber(t);
    REQUIRE(i2 == i);
  }


  std::vector<TextFragment> testVec{"10203.f", "0", "", kobayashi, "a/b/c"};
  for(auto t : testVec)
  {
    auto tPts = textToCodePoints(t);
    auto t2 = codePointsToText(tPts);
    auto eq = (t == t2);
    REQUIRE(t == t2);
  }
  
  TextFragment footxt = "foo.txt";
  REQUIRE(textUtils::stripExtension(footxt) == "foo");
  REQUIRE(textUtils::getExtension(footxt) == "txt");
}

TEST_CASE("madronalib/core/text/composeAccents", "[text]")
{
  using textUtils::composeAccents;

  // decomposed, as macOS returns file names: u + U+0308
  REQUIRE(composeAccents("Gru\xCC\x88nfeld") == TextFragment("Gr\xC3\xBCnfeld"));

  // text with no combining marks is unchanged
  REQUIRE(composeAccents("Grunfeld") == TextFragment("Grunfeld"));
  REQUIRE(composeAccents("Gr\xC3\xBCnfeld") == TextFragment("Gr\xC3\xBCnfeld"));
  REQUIRE(composeAccents("") == TextFragment(""));
  const char* kobayashi("\xE5\xB0\x8F\xE6\x9E\x97\x20\xE5\xB0\x8A");
  REQUIRE(composeAccents(kobayashi) == TextFragment(kobayashi));

  // upper case, and a mark at the end of the text: U + diaeresis, e + acute
  REQUIRE(composeAccents("U\xCC\x88" "be") == TextFragment("\xC3\x9C" "be"));
  REQUIRE(composeAccents("cafe\xCC\x81") == TextFragment("caf\xC3\xA9"));

  // Latin Extended-A: c + caron, o + double acute
  REQUIRE(composeAccents("c\xCC\x8C") == TextFragment("\xC4\x8D"));
  REQUIRE(composeAccents("o\xCC\x8B") == TextFragment("\xC5\x91"));

  // a mark with no base, and a pair with no precomposed form, are left alone
  REQUIRE(composeAccents("\xCC\x88u") == TextFragment("\xCC\x88u"));
  REQUIRE(composeAccents("q\xCC\x88") == TextFragment("q\xCC\x88"));

  // two marks in a row: the first composes, the second is left alone
  REQUIRE(composeAccents("u\xCC\x88\xCC\x81") == TextFragment("\xC3\xBC\xCC\x81"));

  // every table entry composes to a single code point
  REQUIRE(composeAccents("A\xCC\x8A").lengthInCodePoints() == 1);
  REQUIRE(composeAccents("z\xCC\x8C").lengthInCodePoints() == 1);
  REQUIRE(composeAccents("y\xCC\x88") == TextFragment("\xC3\xBF"));
  REQUIRE(composeAccents("Y\xCC\x88") == TextFragment("\xC5\xB8"));
}

TEST_CASE("madronalib/core/text/collateAccents", "[text]")
{
  using textUtils::collate;
  const TextFragment decomposed("gru\xCC\x88nfeld");
  const TextFragment composed("gr\xC3\xBCnfeld");

  // the two forms of the same name are equal: neither sorts before the other
  REQUIRE(!collate(decomposed, composed));
  REQUIRE(!collate(composed, decomposed));

  // in either form the name sorts with its unaccented letter:
  // after "gra" and "grunfeld", before "grunt" and "grv"
  for (const TextFragment& name : {decomposed, composed})
  {
    REQUIRE(collate("gra", name));
    REQUIRE(collate("grunfeld", name));
    REQUIRE(!collate(name, "grunfeld"));
    REQUIRE(collate(name, "grunt"));
    REQUIRE(collate(name, "grv"));
    REQUIRE(!collate("grv", name));
  }

  // Latin Extended-A: c + caron sorts with c
  REQUIRE(collate("b", "c\xCC\x8C"));
  REQUIRE(collate("\xC4\x8D", "d"));

  // unaccented text sorts as before: letters in order, lower case first within a letter
  REQUIRE(collate("abc", "abd"));
  REQUIRE(collate("a", "A"));
  REQUIRE(!collate("A", "a"));
  REQUIRE(collate("ab", "abc"));
  REQUIRE(!collate("abc", "abc"));
}

TEST_CASE("madronalib/core/text/numbers", "[text]")
{
  // basic round-trip: addFinalNumber then stripFinalNumber recovers original
  textUtils::NameMaker namer;
  for (int i = 0; i < 10; ++i)
  {
    int num = i * 39620;
    TextFragment name(namer.nextName());
    TextFragment withNum = textUtils::addFinalNumber(name, num);
    TextFragment stripped = textUtils::stripFinalNumber(withNum);
    int finalNumber = textUtils::getFinalNumber(withNum);

    REQUIRE(name == stripped);
    REQUIRE(num == finalNumber);
  }

  // stripping a name with no final number returns it unchanged
  REQUIRE(textUtils::stripFinalNumber(TextFragment("hello")) == "hello");
  REQUIRE(textUtils::stripFinalNumber(TextFragment("")) == "");

  // all digits
  REQUIRE(textUtils::stripFinalNumber(TextFragment("12345")) == "");

  // single trailing digit
  REQUIRE(textUtils::stripFinalNumber(TextFragment("foo1")) == "foo");
}
