// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// The write guard's string helpers with no C runtime calls, so the
// guard DLL and launcher import only kernel32 and ntdll.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_TEXT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_TEXT_WIN_H_

#include <windows.h>

namespace write_guard {

inline size_t Length(const wchar_t* text) {
  size_t length = 0;
  while (text[length]) {
    ++length;
  }
  return length;
}

inline bool Equal(const wchar_t* a, const wchar_t* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

inline bool EqualAscii(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

inline void CopyChars(wchar_t* out, const wchar_t* in, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    out[i] = in[i];
  }
}

inline void CopyBytes(void* out, const void* in, size_t count) {
  auto* o = static_cast<unsigned char*>(out);
  const auto* i = static_cast<const unsigned char*>(in);
  for (size_t n = 0; n < count; ++n) {
    o[n] = i[n];
  }
}

// Returns the first occurrence of |needle| in |text|, or nullptr.
inline const wchar_t* Find(const wchar_t* text, const wchar_t* needle) {
  const size_t needle_length = Length(needle);
  for (; *text; ++text) {
    size_t i = 0;
    while (i < needle_length && text[i] == needle[i]) {
      ++i;
    }
    if (i == needle_length) {
      return text;
    }
  }
  return nullptr;
}

// A bounded line of text; appends past the end are dropped.
class Text {
 public:
  static constexpr size_t kCapacity = 2048;

  Text& Add(const wchar_t* text) { return AddN(text, Length(text)); }
  Text& AddN(const wchar_t* text, size_t count) {
    size_t i = 0;
    for (; i < count && length_ + 1 < kCapacity; ++i) {
      buffer_[length_++] = text[i];
    }
    buffer_[length_] = 0;
    cut_ = cut_ || i < count;
    return *this;
  }
  Text& Ascii(const char* text) {
    for (; *text && length_ + 1 < kCapacity; ++text) {
      buffer_[length_++] = static_cast<wchar_t>(*text);
    }
    buffer_[length_] = 0;
    cut_ = cut_ || *text != 0;
    return *this;
  }
  // Ends a line with "\n". When |cut|, or when an append here was dropped or
  // the "\n" has no room, |cut_mark| goes before it, over the last characters
  // kept when there is no room for both.
  Text& EndLine(const wchar_t* cut_mark, bool cut) {
    const wchar_t newline = L'\n';
    if (!cut && !cut_ && length_ + 1 < kCapacity) {
      return AddN(&newline, 1);
    }
    const size_t mark_length = Length(cut_mark);
    if (length_ + mark_length + 2 > kCapacity) {
      length_ = kCapacity - mark_length - 2;
    }
    CopyChars(buffer_ + length_, cut_mark, mark_length);
    length_ += mark_length;
    buffer_[length_++] = newline;
    buffer_[length_] = 0;
    cut_ = true;
    return *this;
  }
  Text& Dec(unsigned long long value) {
    wchar_t digits[24];
    size_t count = 0;
    do {
      digits[count++] = static_cast<wchar_t>(L'0' + value % 10);
      value /= 10;
    } while (value);
    while (count) {
      wchar_t c = digits[--count];
      AddN(&c, 1);
    }
    return *this;
  }
  Text& Hex(unsigned long long value) {
    static const wchar_t kDigits[] = L"0123456789abcdef";
    Add(L"0x");
    wchar_t digits[20];
    size_t count = 0;
    do {
      digits[count++] = kDigits[value & 0xF];
      value >>= 4;
    } while (value);
    while (count) {
      wchar_t c = digits[--count];
      AddN(&c, 1);
    }
    return *this;
  }
  const wchar_t* get() const { return buffer_; }
  size_t length() const { return length_; }
  // True once an append did not fit.
  bool cut() const { return cut_; }

  // Writes the text as UTF-8 to |handle|.
  void WriteTo(HANDLE handle) const {
    char utf8[kCapacity * 3];
    const int bytes =
        ::WideCharToMultiByte(CP_UTF8, 0, buffer_, static_cast<int>(length_),
                              utf8, sizeof(utf8), nullptr, nullptr);
    DWORD written = 0;
    if (bytes > 0) {
      ::WriteFile(handle, utf8, static_cast<DWORD>(bytes), &written, nullptr);
    }
  }

 private:
  wchar_t buffer_[kCapacity] = {};
  size_t length_ = 0;
  bool cut_ = false;
};

}  // namespace write_guard

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_TEXT_WIN_H_
