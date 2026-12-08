// madronalib: a C++ framework for DSP applications.
// Copyright (c) 2026 Madrona Labs LLC. http://www.madronalabs.com
// Distributed under the MIT license: http://madrona-labs.mit-license.org/

#include "MLTextUtils.h"

#include <cstring>
#include <cmath>

#include "MLDSPMath.h"
#include "MLMemoryUtils.h"
#include "aes256.h"
#include "utf.hpp"

namespace ml
{
namespace textUtils
{
static const int npos = -1;

bool isDigit(CodePoint c)
{
  if (c >= '0' && c <= '9') return true;
  return false;
}
bool isASCII(CodePoint c) { return (c < 0x7f); }

bool isLatin(CodePoint c)
{
  // includes Latin-1 Supplement
  return (c <= 0xFF);
}

bool isWhitespace(CodePoint ch)
{
  return (ch >= 0x0009 && ch <= 0x000D) || ch == 0x0020 || ch == 0x0085 || ch == 0x00A0 ||
         ch == 0x1680 || (ch >= 0x2000 && ch <= 0x200A) || ch == 0x2028 || ch == 0x2029 ||
         ch == 0x202F || ch == 0x205F || ch == 0x3000;
}

bool isCJK(CodePoint ch)
{
  return (ch >= 0x4E00 && ch <= 0x9FBF)      // CJK Unified Ideographs
         || (ch >= 0x2E80 && ch <= 0x2FDF)   // CJK Radicals Supplement & Kangxi Radicals
         || (ch >= 0x2FF0 && ch <= 0x30FF)   // Ideographic Description Characters, CJK Symbols
                                             // and Punctuation & Japanese
         || (ch >= 0x3100 && ch <= 0x31BF)   // Korean
         || (ch >= 0xAC00 && ch <= 0xD7AF)   // Hangul Syllables
         || (ch >= 0xF900 && ch <= 0xFAFF)   // CJK Compatibility Ideographs
         || (ch >= 0xFE30 && ch <= 0xFE4F)   // CJK Compatibility Forms
         || (ch >= 0x31C0 && ch <= 0x4DFF);  // Other extensions
}

size_t digitsToNaturalNumber(const char32_t* p, size_t n)
{
  constexpr int kMaxDigits = 16;
  if (n >= kMaxDigits) return -1;

  if (!p) return 0;
  size_t v = 0;
  size_t d;
  char c;

  for (int i = 0; i < n; ++i)
  {
    c = p[i];
    if (c >= '0' && c <= '9')
      d = (c - '0');
    else
      break;
    v = (v * 10) + d;
  }
  return v;
}

size_t textToNaturalNumber(const TextFragment& frag)
{
  std::vector<CodePoint> vec = textToCodePoints(frag);
  return digitsToNaturalNumber(vec.data(), vec.size());
}

TextFragment naturalNumberToText(size_t i)
{
  constexpr size_t kMaxDigits = 16;

  char buf[kMaxDigits]{};
  char* p = buf + kMaxDigits - 1;
  char* end = p;

  // null-terminate the string
  *end = 0;

  // work backwards
  do
  {
    p--;
    if (p < buf) return "overflow";
    size_t iOver10 = i / 10;
    char digit = '0' + (i - iOver10 * 10);
    *p = digit;
    i = iOver10;
  } while (i != 0);
  return (TextFragment(p, end - p));
}

// numeric

char* carryDecimalChars(char* writePtr, char* buf)
{
  // round up.
  char* roundPtr{writePtr};
  while (1)
  {
    roundPtr--;
    if (*roundPtr == '.') roundPtr--;  // skip decimal
    if (roundPtr < buf)
    {
      // past the beginning! all digits were 9 and now are all 0.
      // shift entire number and add initial 1
      for (char* shiftPtr = writePtr; shiftPtr > buf; shiftPtr--)
      {
        *shiftPtr = *(shiftPtr - 1);
      }
      *buf = '1';
      return writePtr + 1;
      break;
    }
    else
    {
      unsigned char d = *roundPtr;
      if (d < '9')
      {
        *roundPtr = (d + 1);
        break;
      }
      else
      {
        // carry
        *roundPtr = '0';
      }
    }
  }
  return writePtr;
}

constexpr int kTableZeroOffset{38};

constexpr float powersOfTen[kTableZeroOffset * 2 + 1]{
    1e-38, 1e-37, 1e-36, 1e-35, 1e-34, 1e-33, 1e-32, 1e-31, 1e-30, 1e-29, 1e-28, 1e-27, 1e-26,
    1e-25, 1e-24, 1e-23, 1e-22, 1e-21, 1e-20, 1e-19, 1e-18, 1e-17, 1e-16, 1e-15, 1e-14, 1e-13,
    1e-12, 1e-11, 1e-10, 1e-09, 1e-08, 1e-07, 1e-06, 1e-05, 1e-04, 1e-03, 1e-02, 1e-01, 1e+00,
    1e+01, 1e+02, 1e+03, 1e+04, 1e+05, 1e+06, 1e+07, 1e+08, 1e+09, 1e+10, 1e+11, 1e+12, 1e+13,
    1e+14, 1e+15, 1e+16, 1e+17, 1e+18, 1e+19, 1e+20, 1e+21, 1e+22, 1e+23, 1e+24, 1e+25, 1e+26,
    1e+27, 1e+28, 1e+29, 1e+30, 1e+31, 1e+32, 1e+33, 1e+34, 1e+35, 1e+36, 1e+37, 1e+38};

// private for floatNumberToText. note side effects!
char* writeMantissa(float& value, char* startWritePtr, int& exponent, int decimalExponent,
                    int digitsAfterDecimal)
{
  int onesInt;
  char* writePtr = startWritePtr;
  int digitsWritten = 0;

  while (1)
  {
    if (exponent == decimalExponent)
    {
      *writePtr++ = '.';
    }
    onesInt = truncf(value * powersOfTen[kTableZeroOffset - exponent]);
    *writePtr++ = '0' + onesInt;

    value = value - onesInt * powersOfTen[kTableZeroOffset + exponent];
    exponent--;
    if (decimalExponent - exponent >= digitsAfterDecimal) break;
  }

  return writePtr;
}

// converts the given float f to a TextFragment representing a decimal number.
// precision specifies the number of digits after the decimal point.
//
TextFragment floatNumberToText(float f, int precision)
{
  constexpr int kMaxPrecision = 10;

  // absolute value of exponent above/below which we print in scientific notation.
  // this should not be changed without making sure all possible output
  // will fit in the buffer!
  constexpr int kScientificNotationStartExp = 5;

  constexpr int kMaxDigits = 32;
  char buf[kMaxDigits];
  char* writePtr = buf;
  float value = f;
  const int digitsAfterDecimal{std::min(precision, kMaxPrecision)};

  if (std::isnan(f))
  {
    *writePtr++ = 'n';
    *writePtr++ = 'a';
    *writePtr++ = 'n';
  }
  else
  {
    if (value < 0)
    {
      value = -value;
      *writePtr++ = '-';
    }
    if (value > powersOfTen[kTableZeroOffset * 2])
    {
      *writePtr++ = 'i';
      *writePtr++ = 'n';
      *writePtr++ = 'f';
    }
    else if (value < powersOfTen[0])
    {
      *writePtr++ = '0';
      *writePtr++ = '.';
    }
    else
    {
      // get the exponent using linear search, starting from center
      int y = kTableZeroOffset;
      while (value > powersOfTen[y])
      {
        y++;
      }
      while (value < powersOfTen[y])
      {
        y--;
      }

      int exponent = y - kTableZeroOffset;
      int sciExponent = exponent;
      int absExponent = std::abs(exponent);
      bool doScientific = (absExponent >= kScientificNotationStartExp);

      // get location of decimal point as exponent
      int decimalExponent;
      if (doScientific)
      {
        // exponent is after one decimal place.
        decimalExponent = exponent - 1;
      }
      else
      {
        // exponent is always between 10^0 and 10^-1.
        decimalExponent = -1;

        // decimal notation: write any leading zeroes
        if (exponent < -1)
        {
          *writePtr++ = '0';
          *writePtr++ = '.';
          for (int i = 0; i < -exponent - 1; ++i)
          {
            *writePtr++ = '0';
          }
        }
        else if (exponent == -1)
        {
          *writePtr++ = '0';
        }
      }

      // write mantissa
      writePtr = writeMantissa(value, writePtr, exponent, decimalExponent, digitsAfterDecimal);

      // round and carry leftover value
      int onesInt = truncf(value * powersOfTen[kTableZeroOffset - exponent]);
      if (onesInt >= 5)
      {
        writePtr = carryDecimalChars(writePtr, buf);
      }

      if (doScientific)
      {
        // finish by writing exponent
        *writePtr++ = 'e';
        *writePtr++ = sciExponent >= 0 ? '+' : '-';
        *writePtr++ = '0' + absExponent / 10;
        *writePtr++ = '0' + absExponent % 10;
      }
    }
  }
  return TextFragment(buf, writePtr - buf);
}

float textToFloatNumber(const char* input)
{
  float sign{1}, intPart{0}, fracPart{0}, fracPlace{1}, expSign{1}, exp{0};
  bool hasExp = false;
  auto it = input;
  constexpr char digits[]{"0123456789"};
  std::vector<std::pair<const char*, std::function<void()> > > segments{
      {"nan", [&]() { intPart = std::numeric_limits<float>::quiet_NaN(); }},
      {"-", [&]() { sign = -sign; }},
      {"inf", [&]() { intPart = std::numeric_limits<float>::infinity(); }},
      {digits, [&]() { intPart = intPart * 10.f + (*it - '0'); }},
      {".", [&]() {}},
      {digits, [&]() { fracPart += (*it - '0') * (fracPlace *= 0.1f); }},
      {"e+", [&]() { hasExp = true; }},
      {"-", [&]() { expSign = -expSign; }},
      {digits, [&]() { exp = exp * 10.f + (*it - '0'); }}};
  for (auto segment : segments)
  {
    const char* cBegin = segment.first;
    const char* cEnd = cBegin + strlen(cBegin);
    while (std::find(cBegin, cEnd, *it) != cEnd)
    {
      segment.second();
      ++it;
    }
  }
  float base = sign * (intPart + fracPart);
  return hasExp ? base * powf(10.f, exp * expSign) : base;
}

float textToFloatNumber(const TextFragment& frag) { return textToFloatNumber(frag.getText()); }

TextFragment addFinalNumber(TextFragment t, int n)
{
  return TextFragment(t, textUtils::naturalNumberToText(n));
}

TextFragment stripFinalNumber(TextFragment frag)
{
  const char* text = frag.getText();
  size_t len = frag.lengthInBytes();
  if (len == 0) return frag;

  // digits are single-byte ASCII in UTF-8, so we can scan bytes directly
  if (!textUtils::isDigit(text[len - 1])) return frag;

  // scan backwards past trailing digits
  size_t pos = len - 1;
  while (pos > 0 && textUtils::isDigit(text[pos - 1]))
  {
    --pos;
  }

  return TextFragment(text, pos);
}

int getFinalNumber(TextFragment frag)
{
  auto it = frag.begin();

  for (; it != frag.end(); it++)
  {
    if (textUtils::isDigit(*it))
    {
      break;
    }
  }

  int v = 0;
  int d;
  char c;

  for (; it != frag.end(); it++)
  {
    char c = *it;
    if (c >= '0' && c <= '9')
      d = (c - '0');
    else
      break;
    v = (v * 10) + d;
  }

  return v;
}

int findFirst(const TextFragment& frag, const CodePoint b)
{
  int r = npos;
  if (!frag) return r;
  int i = 0;
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return r;
    if (c == b)
    {
      r = i;
      break;
    }
    i++;
  }
  return r;
}

int findLast(const TextFragment& frag, const CodePoint b)
{
  int r = npos;
  if (!frag) return r;
  int i = 0;
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return r;
    if (c == b)
    {
      r = i;
    }
    i++;
  }
  return r;
}

int findFirst(const TextFragment& frag, std::function<bool(CodePoint)> matchFn)
{
  int r = npos;
  if (!frag) return r;
  int i = 0;
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return r;
    if (matchFn(c))
    {
      r = i;
      break;
    }
    i++;
  }
  return r;
}

// TODO dumb, have to call matchFn on each code point because we have no reverse
// iterator
int findLast(const TextFragment& frag, std::function<bool(CodePoint)> matchFn)
{
  int r = npos;
  if (!frag) return r;
  int i = 0;
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return r;
    if (matchFn(c))
    {
      r = i;
    }
    i++;
  }
  return r;
}

TextFragment subText(const TextFragment& frag, size_t start, size_t end)
{
  // this impl does an unneccesary copy, to keep TextFragment very simple for
  // now.
  if (!frag) return TextFragment();
  if (start >= end) return TextFragment();

  // temp buffer big enough to hold whole input fragment if needed.
  // we won't know the output fragment size in bytes until iterating the code
  // points.
  size_t len = frag.lengthInBytes();
  SmallStackBuffer<char, kShortFragmentSizeInChars> temp(len);
  char* buf = temp.data();
  char* pb = buf;

  auto first = TextFragment::Iterator(frag.getText());
  auto it = first;
  for (int i = 0; i < start; ++i)
  {
    ++it;
  }

  for (int i = 0; i < end - start; ++i)
  {
    // write the codepoint as UTF-8 to the buffer
    if (!validateCodePoint(*it)) return TextFragment();
    pb = utf::internal::utf_traits<utf::utf8>::encode(*it, pb);
    ++it;
  }

  return TextFragment(buf, pb - buf);
}

TextFragment map(const TextFragment& frag, std::function<CodePoint(CodePoint)> f)
{
  if (!frag) return TextFragment();
  std::vector<CodePoint> vec = textToCodePoints(frag);
  std::transform(vec.begin(), vec.end(), vec.begin(), f);
  return codePointsToText(vec);
}

TextFragment reduce(const TextFragment& frag, std::function<bool(CodePoint)> matchFn)
{
  if (!frag) return TextFragment();
  size_t len = frag.lengthInBytes();
  SmallStackBuffer<char, kShortFragmentSizeInChars> temp(len);
  char* buf = temp.data();
  char* pb = buf;

  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return TextFragment();
    if (matchFn(c))
    {
      pb = utf::internal::utf_traits<utf::utf8>::encode(c, pb);
    }
  }

  return TextFragment(buf, pb - buf);
}

TextFragment replace(const TextFragment& frag, CodePoint toFind, CodePoint toReplace)
{
  TextFragment r{};
  for (const CodePoint c : frag)
  {
    if (c == toFind)
    {
      r = TextFragment(r, toReplace);
    }
    else
    {
      r = TextFragment(r, c);
    }
  }
  return r;
}

// one row per combining mark: the base letters it can follow, and the
// precomposed code point for each base in the same order.
// Written as \u escapes: without /utf-8, MSVC misreads accented letters in source.
struct AccentRow
{
  CodePoint mark;
  const char* bases;
  const char16_t* composed;
};

static const AccentRow kAccentRows[] = {
    // grave
    {0x0300, "AEIOUaeiou", u"\u00C0\u00C8\u00CC\u00D2\u00D9\u00E0\u00E8\u00EC\u00F2\u00F9"},
    // acute
    {0x0301, "AEIOUYaeiouyCcLlNnRrSsZz",
     u"\u00C1\u00C9\u00CD\u00D3\u00DA\u00DD\u00E1\u00E9\u00ED\u00F3\u00FA\u00FD"
     u"\u0106\u0107\u0139\u013A\u0143\u0144\u0154\u0155\u015A\u015B\u0179\u017A"},
    // circumflex
    {0x0302, "AEIOUaeiouCcGgHhJjSsWwYy",
     u"\u00C2\u00CA\u00CE\u00D4\u00DB\u00E2\u00EA\u00EE\u00F4\u00FB"
     u"\u0108\u0109\u011C\u011D\u0124\u0125\u0134\u0135\u015C\u015D\u0174\u0175"
     u"\u0176\u0177"},
    // tilde
    {0x0303, "ANOanoIiUu", u"\u00C3\u00D1\u00D5\u00E3\u00F1\u00F5\u0128\u0129\u0168\u0169"},
    // macron
    {0x0304, "AaEeIiOoUu", u"\u0100\u0101\u0112\u0113\u012A\u012B\u014C\u014D\u016A\u016B"},
    // breve
    {0x0306, "AaEeGgIiOoUu",
     u"\u0102\u0103\u0114\u0115\u011E\u011F\u012C\u012D\u014E\u014F\u016C\u016D"},
    // dot above
    {0x0307, "CcEeGgIZz", u"\u010A\u010B\u0116\u0117\u0120\u0121\u0130\u017B\u017C"},
    // diaeresis
    {0x0308, "AEIOUaeiouyY",
     u"\u00C4\u00CB\u00CF\u00D6\u00DC\u00E4\u00EB\u00EF\u00F6\u00FC\u00FF\u0178"},
    // ring above
    {0x030A, "AaUu", u"\u00C5\u00E5\u016E\u016F"},
    // double acute
    {0x030B, "OoUu", u"\u0150\u0151\u0170\u0171"},
    // caron
    {0x030C, "CcDdEeLlNnRrSsTtZz",
     u"\u010C\u010D\u010E\u010F\u011A\u011B\u013D\u013E\u0147\u0148\u0158\u0159"
     u"\u0160\u0161\u0164\u0165\u017D\u017E"},
    // cedilla
    {0x0327, "CcGgKkLlNnRrSsTt",
     u"\u00C7\u00E7\u0122\u0123\u0136\u0137\u013B\u013C\u0145\u0146\u0156\u0157"
     u"\u015E\u015F\u0162\u0163"},
    // ogonek
    {0x0328, "AaEeIiUu", u"\u0104\u0105\u0118\u0119\u012E\u012F\u0172\u0173"},
};

// return the precomposed code point for base + mark, or 0 if we have none.
static CodePoint composePair(CodePoint base, CodePoint mark)
{
  if (base > 0x7F) return 0;
  for (const AccentRow& row : kAccentRows)
  {
    if (row.mark != mark) continue;
    const char* p = strchr(row.bases, static_cast<char>(base));
    return (p && *p) ? static_cast<CodePoint>(row.composed[p - row.bases]) : 0;
  }
  return 0;
}

TextFragment composeAccents(const TextFragment& frag)
{
  // U+0300..U+036F encode in UTF-8 with a lead byte of 0xCC or 0xCD. Most
  // text has neither, and is returned as is.
  const char* bytes = frag.getText();
  size_t len = frag.lengthInBytes();
  bool hasMark = false;
  for (size_t i = 0; i < len; ++i)
  {
    unsigned char b = static_cast<unsigned char>(bytes[i]);
    if ((b == 0xCC) || (b == 0xCD))
    {
      hasMark = true;
      break;
    }
  }
  if (!hasMark) return frag;

  std::vector<CodePoint> in = textToCodePoints(sanitizeUTF8(frag));
  std::vector<CodePoint> out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i)
  {
    CodePoint composed = (i + 1 < in.size()) ? composePair(in[i], in[i + 1]) : 0;
    if (composed)
    {
      out.push_back(composed);
      ++i;
    }
    else
    {
      out.push_back(in[i]);
    }
  }
  return codePointsToText(out);
}

std::vector<TextFragment> split(TextFragment frag, CodePoint delimiter)
{
  std::vector<TextFragment> output;
  int start = 0;
  int end = 0;
  int pieceLen = 0;
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return std::vector<TextFragment>();
    pieceLen++;
    end++;
    if (c == delimiter)
    {
      if (pieceLen > 1)
      {
        output.push_back(subText(frag, start, end - 1));
      }
      start = end;
      pieceLen = 0;
    }
  }
  if (pieceLen > 0)
  {
    output.push_back(subText(frag, start, end));
  }
  return output;
}

TextFragment join(const std::vector<TextFragment>& vec)
{
  TextFragment sum;
  size_t len = vec.size();
  for (int i = 0; i < len; ++i)
  {
    TextFragment frag = vec[i];
    sum = TextFragment(sum, vec[i]);
  }
  return sum;
}

TextFragment join(const std::vector<TextFragment>& vec, CodePoint delimiter)
{
  TextFragment delimFrag(delimiter);
  TextFragment sum;
  size_t len = vec.size();
  for (int i = 0; i < len; ++i)
  {
    TextFragment frag = vec[i];
    sum = TextFragment(sum, vec[i]);
    if ((i >= 0) && (i < len - 1))
    {
      sum = TextFragment(sum, delimFrag);
    }
  }
  return sum;
}

TextFragment stripExtension(const TextFragment& frag)
{
  int dotLoc = findLast(frag, '.');
  if (dotLoc >= 0)
  {
    return subText(frag, 0, dotLoc);
  }
  return frag;
}

TextFragment getExtension(const TextFragment& frag)
{
  int dotLoc = findLast(frag, '.');
  if (dotLoc >= 0)
  {
    size_t len = frag.lengthInCodePoints();
    return subText(frag, dotLoc + 1, len);
  }
  return TextFragment();
}

TextFragment getShortFileName(const TextFragment& frag)
{
  int slashLoc = findLast(frag, '/');
  if (slashLoc >= 0)
  {
    return subText(frag, slashLoc + 1, frag.lengthInCodePoints());
  }
  return frag;
}

TextFragment getPath(const TextFragment& frag)
{
  int slashLoc = findLast(frag, '/');
  if (slashLoc >= 0)
  {
    return subText(frag, 0, slashLoc);
  }
  return frag;
}

// TODO extend to recognize Cyrillic and other scripts
Symbol bestScriptForTextFragment(const TextFragment& frag)
{
  for (const CodePoint c : frag)
  {
    if (!validateCodePoint(c)) return "unknown";
    // if there are any CJK characters, return CJK
    if (isCJK(c))
    {
      return "cjk";
    }
    else if (!isLatin(c))
    {
      return "unknown";
    }
  }
  return "latin";
}

static constexpr char base64table[]{
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/="};

TextFragment base64Encode(const std::vector<uint8_t>& in)
{
  std::vector<char> out;

  // val accumulates shifted-in bytes; signed overflow here is UB, and the
  // shifts routinely push past the sign bit on inputs of any length.
  unsigned int val = 0;
  int valb = -6;
  for (uint8_t c : in)
  {
    val = (val << 8) + c;
    valb += 8;
    while (valb >= 0)
    {
      out.push_back(base64table[(val >> valb) & 0x3F]);
      valb -= 6;
    }
  }
  if (valb > -6) out.push_back(base64table[((val << 8) >> (valb + 8)) & 0x3F]);
  while (out.size() % 4) out.push_back('=');
  out.push_back(0);
  return TextFragment(out.data());
}

std::vector<uint8_t> base64Decode(const TextFragment& in)
{
  // in every call we build a reverse lookup table.
  // TODO this could probably be made once in a constexpr
  std::vector<int> T(256, -1);
  for (int i = 0; i < 64; i++) T[base64table[i]] = i;

  std::vector<uint8_t> out;
  // unsigned for the same reason as base64Encode -- and this one decodes
  // clipboard text, so the input is entirely outside our control.
  unsigned int val = 0;
  int valb = -8;
  for (uint8_t c : in)
  {
    if (T[c] == -1) break;
    val = (val << 6) + T[c];
    valb += 6;
    if (valb >= 0)
    {
      out.push_back(char((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

TextFragment stripWhitespaceAtEnds(const TextFragment& frag)
{
  std::function<bool(CodePoint)> f([](CodePoint c) { return !isWhitespace(c); });
  int first = findFirst(frag, f);
  int last = findLast(frag, f);
  if ((first == npos) || (last == npos)) return TextFragment();
  return (subText(frag, first, last + 1));
}

TextFragment stripAllWhitespace(const TextFragment& frag)
{
  std::function<bool(CodePoint)> f([](CodePoint c) { return !isWhitespace(c); });
  return reduce(frag, f);
}

std::vector<uint8_t> AES256CBCEncode(const std::vector<uint8_t>& input,
                                     const std::vector<uint8_t>& key,
                                     const std::vector<uint8_t>& iv)
{
  if (!(input.size() > 0) || !(key.size() == 32) || !(iv.size() == 32))
    return std::vector<uint8_t>();

  aes256_context ctx;
  aes256_init(&ctx, key.data());

  const int blockSize = 16;
  size_t inputSize = input.size();
  size_t blocks = inputSize / blockSize + 1;
  size_t paddedSize = blockSize * (blocks);

  // add PKCS padding
  std::vector<uint8_t> plaintext = input;
  plaintext.resize(paddedSize);
  size_t padBytes = paddedSize - inputSize;
  for (size_t i = inputSize; i < paddedSize; ++i)
  {
    plaintext[i] = padBytes;
  }

  std::vector<uint8_t> ciphertext(paddedSize);
  uint8_t currentIV[blockSize];
  uint8_t workVector[blockSize];

  for (size_t i = 0; i < blockSize; ++i)
  {
    currentIV[i] = iv[i];
  }

  for (size_t b = 0; b < blocks; ++b)
  {
    // get plaintext XOR IV
    for (size_t i = 0; i < blockSize; ++i)
    {
      workVector[i] = plaintext[b * blockSize + i] ^ currentIV[i];
    }

    aes256_encrypt_ecb(&ctx, workVector);

    // write to ciphertext, get new IV
    for (size_t i = 0; i < blockSize; ++i)
    {
      ciphertext[b * blockSize + i] = workVector[i];
      currentIV[i] = workVector[i];
    }
  }

  aes256_done(&ctx);
  return ciphertext;
}

std::vector<uint8_t> AES256CBCDecode(const std::vector<uint8_t>& cipher,
                                     const std::vector<uint8_t>& key,
                                     const std::vector<uint8_t>& iv)
{
  if (!(cipher.size() > 0) || (key.size() < 32) || (iv.size() < 32)) return std::vector<uint8_t>();

  aes256_context ctx;
  aes256_init(&ctx, key.data());

  const int blockSize = 16;
  size_t blocks = cipher.size() / blockSize;

  std::vector<uint8_t> plaintext(blockSize * blocks);

  uint8_t currentIV[blockSize];
  uint8_t nextIV[blockSize];
  uint8_t workVector[blockSize];

  for (int i = 0; i < blockSize; ++i)
  {
    currentIV[i] = iv[i];
  }

  for (int b = 0; b < blocks; ++b)
  {
    // get next cipher block and use ciphertext as next IV
    for (int i = 0; i < blockSize; ++i)
    {
      workVector[i] = cipher[b * blockSize + i];
      nextIV[i] = workVector[i];
    }

    aes256_decrypt_ecb(&ctx, workVector);

    // write to plaintext, XOR work vector with IV
    for (int i = 0; i < blockSize; ++i)
    {
      workVector[i] ^= currentIV[i];
      plaintext[b * blockSize + i] = workVector[i];
      currentIV[i] = nextIV[i];
    }
  }

  aes256_done(&ctx);

  // remove PKCS padding
  size_t paddedSize = plaintext.size();
  if (paddedSize % blockSize == 0)
  {
    int padBytes = plaintext[paddedSize - 1];
    if ((padBytes <= 16) && (padBytes < paddedSize))
    {
      plaintext.resize(paddedSize - padBytes);
    }
  }

  return plaintext;
}

// return the unaccented letter for a precomposed letter in our accent table,
// or c itself for anything else.
static CodePoint baseLetter(CodePoint c)
{
  if ((c < 0xC0) || (c > 0x17E)) return c;
  for (const AccentRow& row : kAccentRows)
  {
    for (size_t i = 0; row.bases[i]; ++i)
    {
      if (static_cast<CodePoint>(row.composed[i]) == c) return static_cast<CodePoint>(row.bases[i]);
    }
  }
  return c;
}

bool collate(const TextFragment& aIn, const TextFragment& bIn)
{
  // compose accents, so that a name sorts the same way whether it arrives
  // decomposed (as file names do on macOS) or precomposed.
  const TextFragment a = composeAccents(aIn);
  const TextFragment b = composeAccents(bIn);

  auto ia = a.begin();
  auto ib = b.begin();

  // order of the first pair of letters that differ only by accent: -1 if a's
  // comes first, 1 if b's does, 0 if there is no such pair.
  int accentOrder = 0;

  int iterEnds = 0;
  while (!iterEnds)
  {
    CodePoint ca = *ia;
    CodePoint cb = *ib;

    if (!validateCodePoint(ca)) return false;
    if (!validateCodePoint(cb)) return false;

    if (ca != cb)
    {
      // the code points differ. an accented letter sorts with its
      // unaccented letter.
      CodePoint ba = baseLetter(ca);
      CodePoint bb = baseLetter(cb);
      if (isLatin(ba) && isLatin(bb))
      {
        char la = tolower(ba);
        char lb = tolower(bb);

        if (la != lb)
        {
          // different letters
          return la < lb;
        }
        else if (ba != bb)
        {
          // different cases but same letter. define lower case as less within
          // letter.
          return ba > bb;
        }
        else
        {
          // same letter and case, different accents. this only decides the
          // order if nothing later in the texts does. the unaccented letter
          // has the lower code point and comes first.
          if (!accentOrder) accentOrder = (ca < cb) ? -1 : 1;
          ++ia;
          ++ib;
        }
      }
      else
      {
        // TODO collate other languages better using miniutf library.
        return ca < cb;
      }
    }
    else
    {
      ++ia;
      ++ib;
    }

    int aEnd = (ia == a.end());
    int bEnd = (ib == b.end());
    iterEnds = (aEnd << 1) | bEnd;
  }

  switch (iterEnds)
  {
    case 1:  // b ended but not a: a > b.
      return false;
    case 2:  // a ended but not b: a < b.
      return true;
    case 3:   // both ended: equal, unless accents differ.
    default:  // impossible
      return accentOrder < 0;
  }
  return false;
}

#pragma mark Symbol utilities

Symbol addFinalNumber(Symbol sym, int n)
{
  TextFragment t(sym.getTextFragment(), textUtils::naturalNumberToText(n));
  return Symbol(t.getText());
}

Symbol stripFinalNumber(Symbol sym)
{
  const TextFragment& frag = sym.getTextFragment();
  const char* text = frag.getText();
  size_t len = frag.lengthInBytes();
  if (len == 0) return sym;

  // digits are single-byte ASCII in UTF-8, so we can scan bytes directly
  if (!textUtils::isDigit(text[len - 1])) return sym;

  // scan backwards past trailing digits
  size_t pos = len - 1;
  while (pos > 0 && textUtils::isDigit(text[pos - 1]))
  {
    --pos;
  }

  return Symbol(TextFragment(text, pos).getText());
}

// if the symbol's text ends in an integer, return that number.
// Otherwise return 0.

int getFinalNumber(Symbol sym)
{
  const TextFragment& frag = sym.getTextFragment();
  auto it = frag.begin();

  for (; it != frag.end(); it++)
  {
    if (textUtils::isDigit(*it))
    {
      break;
    }
  }

  int v = 0;
  int d;
  char c;

  for (; it != frag.end(); it++)
  {
    char c = *it;
    if (c >= '0' && c <= '9')
      d = (c - '0');
    else
      break;
    v = (v * 10) + d;
  }

  return v;
}

Symbol stripFinalCharacter(Symbol sym)
{
  TextFragment frag = sym.getTextFragment();
  size_t len = frag.lengthInCodePoints();
  return Symbol(subText(frag, 0, len - 1));
}

#pragma mark NameMaker

// base-26 arithmetic with letters (A = 0) produces A, B, ... Z, BA, BB ...
const TextFragment NameMaker::nextName()
{
  std::vector<int> digits;
  const int base = 26;
  const char baseChar = 'A';
  int a, m, d, rem;

  a = index++;

  if (!a)
  {
    digits.push_back(0);
  }
  else
    while (a)
    {
      d = a / base;
      m = d * base;
      rem = a - m;
      digits.push_back(rem);
      a = d;
    }

  int c = 0;
  while (digits.size() && (c < maxLen - 1))
  {
    d = digits.back();
    digits.pop_back();

    buf[c++] = static_cast<char>(d) + baseChar;
  }

  buf[c++] = 0;
  return TextFragment(buf);
}

class NoiseGen
{
 public:
  NoiseGen() : seed_(0) {}
  ~NoiseGen() {}

  inline void step() { seed_ = seed_ * 0x0019660D + 0x3C6EF35F; }

  inline uint32_t getIntSample()
  {
    step();
    return seed_;
  }

  void reset() { seed_ = 0; }

 private:
  uint32_t seed_ = 0;
};

static const char kLetters[33] = "aabcdeefghijklmnnoopqrssttuvwxyz";
std::vector<Symbol> makeVectorOfNonsenseSymbols(int len)
{
  NoiseGen randSource;
  std::vector<Symbol> words;
  for (int i = 0; i < len; ++i)
  {
    std::string newStr;
    uint32_t r32 = randSource.getIntSample() >> 16;
    int wordLen = (r32 & 7) + 3;

    for (int j = 0; j < wordLen; ++j)
    {
      r32 = randSource.getIntSample() >> 16;
      int idx = (r32 & 31);
      newStr += (kLetters[idx]);
    }
    words.push_back(Symbol(newStr.c_str()));
  }
  return words;
}

ml::Text formatNumber(const float number, const int digits, const int precision, const bool doSign,
                      Symbol mode) throw()
{
  const std::vector<ml::Text> pitchNames{"A",  "A#", "B", "C",  "C#", "D",
                                         "D#", "E",  "F", "F#", "G",  "G#"};

  const int bufLength = 16;
  char numBuf[bufLength] = {0};
  char format[bufLength] = {0};
  float tweakedNumber;

  // get digits to display
  int m = (precision > 0) ? std::max(digits, precision + 1) : digits;
  int d = ceil(log10f(fabs(number) + 1.));
  int p = (d + precision > m) ? m - d : precision;
  p = std::max(p, 0);

  //  printf("---------number: %-+10.2f\n", number);
  //  printf("---------number: %-+10.8f\n", number);
  //  printf("max: %d, digits: %d, after decimal: %d\n", m, d, p);

  tweakedNumber = number;
  if (mode == "default")
  {
    if (doSign)
    {
      snprintf(format, bufLength, "X-+0%1d.%1df", m, p);
    }
    else
    {
      snprintf(format, bufLength, "X-0%1d.%1df", m, p);
    }
    format[0] = 37;  // '%'
    snprintf(numBuf, bufLength, format, tweakedNumber);
  }
  else if (mode == "ratio")
  {
    bool done = false;
    for (int a = 1; a <= 8 && !done; ++a)
    {
      for (int b = 1; b <= 4 && !done; ++b)
      {
        if (fabs(number - (float)a / (float)b) < 0.001)
        {
          snprintf(numBuf, bufLength, "%d/%d", a, b);
          done = true;
        }
      }
    }
    if (!done)
    {
      if (doSign)
      {
        snprintf(format, bufLength, "X-+0%1d.%1df", m, p);
      }
      else
      {
        snprintf(format, bufLength, "X-0%1d.%1df", m, p);
      }
      format[0] = 37;  // '%'
      snprintf(numBuf, bufLength, format, tweakedNumber);
    }
  }
  else if (mode == "pitch1")  // just show As
  {
    int octave = log2(number / (27.5f - 0.01f));
    float quant = (pow(2.f, (float)octave) * 27.5f);
    float distFromOctave = fabs(number - quant);
    if (distFromOctave < 0.01)
    {
      snprintf(format, bufLength, "X-0%1d.%1df\nA%d", m, p, octave);
    }
    else
    {
      snprintf(format, bufLength, "X-0%1d.%1df", m, p);
    }
    format[0] = 37;  // '%'
    snprintf(numBuf, bufLength, format, tweakedNumber);
  }
  else if (mode == "pitch2")  // show all notes
  {
    int note = log2f(number / (27.5f - 0.01f)) * 12.f;
    float quantizedNotePitch = (pow(2.f, (float)note / 12.f) * 27.5f);
    float distFromNote = fabs(number - quantizedNotePitch);
    if (distFromNote < 0.01)
    {
      const int octaveFromC = (note - 3) / 12;
      snprintf(format, bufLength, "X-0%1d.%1df\n%s%d", m, p, pitchNames[note % 12].getText(),
               octaveFromC);
    }
    else
    {
      snprintf(format, bufLength, "X-0%1d.%1df", m, p);
    }
    format[0] = 37;  // '%'
    snprintf(numBuf, bufLength, format, tweakedNumber);
  }
  else if (mode == "db")
  {
    if (doSign)
    {
      snprintf(format, bufLength, "X-+0%1d.%1dfdB", m, p);
    }
    else
    {
      snprintf(format, bufLength, "X-0%1d.%1dfdB", m, p);
    }
    format[0] = 37;  // '%'
    snprintf(numBuf, bufLength, format, tweakedNumber);
  }

  return Text(numBuf);
}

std::string toHex(int value, int width)
{
  const char* digits = "0123456789abcdef";
  std::string hex;

  if (value == 0)
  {
    hex = "0";
  }
  else
  {
    int temp = value;
    while (temp > 0)
    {
      hex = digits[temp % 16] + hex;
      temp /= 16;
    }
  }

  // Pad with zeros
  while (hex.length() < static_cast<size_t>(width))
  {
    hex = "0" + hex;
  }

  return hex;
}

void hexDump(uint8_t* blobData, size_t blobSize)
{
  const int bytesPerRow = 16;

  for (size_t i = 0; i < blobSize; i += bytesPerRow)
  {
    // Print offset
    std::cout << toHex(static_cast<int>(i), 8) << "  ";

    // Print hex values
    for (int j = 0; j < bytesPerRow; ++j)
    {
      if (i + j < blobSize)
      {
        std::cout << toHex(blobData[i + j], 2) << " ";
      }
      else
      {
        std::cout << "   ";  // 3 spaces for missing bytes
      }

      // Add extra space after 8 bytes for readability
      if (j == 7)
      {
        std::cout << " ";
      }
    }

    std::cout << " |";

    // Print ASCII representation
    for (int j = 0; j < bytesPerRow && i + j < blobSize; ++j)
    {
      uint8_t byte = blobData[i + j];
      if (std::isprint(byte) && byte >= 32 && byte <= 126)
      {
        std::cout << static_cast<char>(byte);
      }
      else
      {
        std::cout << ".";
      }
    }

    std::cout << "|" << std::endl;
  }
}

}  // namespace textUtils
}  // namespace ml
