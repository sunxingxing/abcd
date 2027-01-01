// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <iostream>
#include <stdexcept>

namespace {
void Check(std::string_view input, std::string_view expected = {}) {
  const auto result = abcd::artifact::ItaniumFunctionSpelling(input);
  if (expected.empty() ? result.has_value() : !result || *result != expected)
    throw std::runtime_error(std::string(input) + " -> " + result.value_or("<none>"));
}
}  // namespace

int main() try {
  Check("_Z4walkv", "walk()");
  Check("_ZZ4walkiENK3Box4readEd", "walk(int)::Box::read(double) const");
  Check("_ZZ4walkvENKUliE_clEi", "walk()::{lambda(int)#1}::operator()(int) const");
  Check("_ZZ3runIJicEEvDpT_ENUlvE0_4execEv", "run<int, char>(int, char)::{lambda()#2}::exec()");
  Check("_ZZ3runIJEEvDpT_ENUlvE_4execEv", "run<>()::{lambda()#1}::exec()");
  // template<class T> Gate<T::mode> choose(T);
  // template<class T> Gate<Feature<T>::mode> select(T);
  Check("_Z6chooseI5TokenE4GateIXsrT_4modeEES2_", "Gate<Token::mode> choose<Token>(Token)");
  Check("_Z6selectIiE4GateIXsr7FeatureIT_E4modeEES2_", "Gate<Feature<int>::mode> select<int>(int)");
  for (auto name : {"_Z6chooseIiE4GateIXsrT_4modeEES1_", "_Z6chooseI5TokenE4GateIXsrT_4modeES2_",
                    "_Z6chooseI5TokenE4GateIXsrT_5modeEES2_", "_Z6chooseI5TokenE4GateIXsrT_4modeEES4_",
                    "_Z1fIXsr1A1xEEvT_", "_Z1f1AIXsrP1B1xEE"})
    Check(name);
  Check("_ZZ4walkP3BoxEN3Box4showES0_", "walk(Box*)::Box::show(Box*)");
  Check("_ZZ4walkvEN3BoxD1Ev", "walk()::Box::~Box()");
  Check("_ZZNK3Box3getEvEN3TagcvbEv", "Box::get() const::Tag::operator bool()");
  Check("_ZZZ1fvEN1A1gEiENK1B1hEv", "f()::A::g(int)::B::h() const");
  for (auto name : {"_ZZ1fEN1A1gEv", "_ZZ1fviEN1A1gEv", "_ZZ1fvEN1A1gE", "_ZZ1fvE1x",
                    "_ZZ1fvE1xv", "_ZZ1fvEN1A1gEvE", "_ZZ1fIiEvT_EN1A1gET_", "_ZZ1fzvEN1A1gEv"})
    Check(name);
  Check("_Z1fUt_Ut0_S_S0_", "f({unnamed type#1}, {unnamed type#2}, {unnamed type#1}, {unnamed type#2})");
  Check("_ZN1AUt_D1Ev", "A::{unnamed type#1}::~{unnamed type#1}()");
  Check("_ZN1AUt3_C1Ev", "A::{unnamed type#5}::{unnamed type#5}()");
  Check("_Z1fUlvE_UlizE0_", "f({lambda()#1}, {lambda(int, ...)#2})");
  Check("_Z1fN1A1bMUlPiE_ERKS2_", "f(A::b::{lambda(int*)#1}, A::b::{lambda(int*)#1} const&)");
  Check("_Z1fN1A1bMUliE_ENS0_MUldE_E", "f(A::b::{lambda(int)#1}, A::b::{lambda(double)#1})");
  Check("_ZNK1AUliE_clEi", "A::{lambda(int)#1}::operator()(int) const");
  Check("_Z1f3BoxIUlvE2_E", "f(Box<{lambda()#4}>)");
  Check("_Z1fUlPFivEE_S1_", "f({lambda(int (*)())#1}, {lambda(int (*)())#1})");
  for (auto name : {"_Z1fUt", "_Z1fUt01_", "_Z1fUlE_", "_Z1fUlv", "_Z1fUlvE", "_Z1fUlviE_",
                    "_Z1fUliE01_", "_Z1fUliE18446744073709551615_", "_Z1fNUliE_E",
                    "_Z1fNMUliE_E", "_Z1fN1AMiE", "_Z1fUliS_E_", "_ZUlvE_v", "_ZUt_v"})
    Check(name);
  Check("_Z1fM1AiS0_", "f(int A::*, int A::*)");
  Check("_Z1fM1AM1Bi", "f(int B::* A::*)");
  Check("_Z1fM1AKi", "f(int const A::*)");
  Check("_Z1fM1AIiEFivE", "f(int (A<int>::*)())");
  Check("_Z1fM1AFiRiE", "f(int (A::*)(int&))");
  Check("_Z1fM1AVKDoFiiOE", "f(int (A::*)(int) noexcept const volatile &&)");
  Check("_Z1fRKM1AKFivE", "f(int (A::* const&)() const)");
  Check("_Z1fM1AKFivEMS_FivES3_", "f(int (A::*)() const, int (A::*)(), int (A::*)())");
  Check("_Z1fM1AKFivEMS_S0_", "f(int (A::*)() const, int (A::*)() const)");
  Check("_Z1fM1AKFivEM1BS0_S1_S3_", "f(int (A::*)() const, int (B::*)() const, int (A::*)() const, int (B::*)() const)");
  Check("_Z1fM1AFivREMS_FivOES1_S3_", "f(int (A::*)() &, int (A::*)() &&, int (A::*)() &, int (A::*)() &&)");
  Check("_Z1fI1AEvMT_i", "void f<A>(int A::*)");
  Check("_Z1fM1AFiizOE", "f(int (A::*)(int, ...) &&)");
  Check("_Z1fM1AFM1BivE", "f(int B::* (A::*)())");
  Check("_Z1fM1AFiiRERKS1_", "f(int (A::*)(int) &, int (A::* const&)(int) &)");
  Check("_Z1fM1APFiiE", "f(int (* A::*)(int))");
  Check("_Z1fRM1AA3_i", "f(int (A::*&) [3])");
  Check("_Z1fIM1AFivEET_v", "int (A::*f<int (A::*)()>())()");
  Check("_ZNK3BoxcvMS_FvvEEv", "Box::operator void (Box::*)()() const");
  for (auto name : {"_Z1fM", "_Z1fM1A", "_Z1fMii", "_Z1fMP1Ai", "_Z1fM1Av", "_Z1fM1AKv",
                    "_Z1fM1ARi", "_Z1fM1AKFiv", "_Z1fM1AFivROE", "_Z1fM1AFiRE",
                    "_Z1fM1APKFiRE", "_Z1fPFivRE", "_Z1fM1AKFivEPS0_"}) Check(name);
  Check("_Z1fRA3_A4_i", "f(int (&) [3][4])");
  Check("_Z1fPA3_Ki", "f(int const (*) [3])");
  Check("_Z1fRA_i", "f(int (&) [])");
  Check("_Z1fRA3_iS0_", "f(int (&) [3], int (&) [3])");
  Check("_Z1fIA3_cEvRT_", "void f<char [3]>(char (&) [3])");
  Check("_Z1fILm3EEvRAT__i", "void f<3ul>(int (&) [3ul])");
  Check("_Z1fILi2ELi7EEvRAT0__Kc", "void f<2, 7>(char const (&) [7])");
  Check("_Z1fIiERA2_T_v", "int (&f<int>()) [2]");
  Check("_Z1fRA2_PFivES2_", "f(int (* (&) [2])(), int (* (&) [2])())");
  Check("_Z1fA3_PFivE", "f(int (* [3])())");
  Check("_Z1fIJA4_iA3_PiEEvDpRKT_", "void f<int [4], int* [3]>(int const (&) [4], int* const (&) [3])");
  Check("_Z1fIA3_KcEvRKT_", "void f<char const [3]>(char const (&) [3])");
  Check("_Z1fRA3_PiRKS0_", "f(int* (&) [3], int* const (&) [3])");
  Check("_Z1fIA3_PFivEEvRKT_", "void f<int (* [3])()>(int (* const (&) [3])())");
  Check("_Z1fRA3_PA4_i", "f(int (* (&) [3]) [4])");
  for (auto name : {"_Z1fRA", "_Z1fRA3", "_Z1fRA3_", "_Z1fRA03_i", "_Z1fRA2_v",
                    "_Z1fRA2_Kv", "_Z1fRA2_Ri", "_Z1fRA2_FivE", "_Z1fRA2_A_i", "_Z1fIiEA3_iv",
                    "_Z1fIiEvRAT__c", "_Z1fILi2EEvRAT0__i", "_Z1fILi2EEvRAT_i",
                    "_Z1fPFA3_ivE", "_Z1fIA2_iET_v", "_Z1fILin2EEvRAT__i",
                    "_Z1fIA2_iEKT_v", "_Z1fPFKA2_ivE"}) Check(name);
  Check("_Z1fPFivES0_", "f(int (*)(), int (*)())");
  Check("_Z1fPFivERS_", "f(int (*)(), int (&)())");
  Check("_Z1fOFviE", "f(void (&&)(int))");
  Check("_Z1fRKPFiiE", "f(int (* const&)(int))");
  Check("_Z1fPFvPFiiEE", "f(void (*)(int (*)(int)))");
  Check("_Z1fPFvPKczE", "f(void (*)(char const*, ...))");
  Check("_Z1fPFYviE", "f(void (*)(int))");
  Check("_Z1fPDoFviE", "f(void (*)(int) noexcept)");
  Check("_Z1fPFPFiiEdE", "f(int (*(*)(double))(int))");
  Check("_Z1f3BoxIFviEE", "f(Box<void (int)>)");
  Check("_Z1fPFPKcRiE", "f(char const* (*)(int&))");
  Check("_Z1fIiEvPFT_S0_E", "void f<int>(int (*)(int))");
  Check("_Z1fPFvvEPFS0_iE", "f(void (*)(), void (*(*)(int))())");
  Check("_Z1fIPFivEET_v", "int (*f<int (*)()>())()");
  Check("_Z1fIiEKPFivEv", "int (* const f<int>())()");
  for (auto name : {"_Z1fPFvE", "_Z1fPFvv", "_Z1fPFvviE", "_Z1fPFvi", "_Z1fPFvzvE",
                    "_Z1fPFivvE", "_Z1fPKFviE", "_Z1fPFviEPKS_", "_Z1fPFFviEvE",
                    "_Z1fIFviEET_v", "_Z1fPFviRE", "_Z1fPDoivE"})
    Check(name);
  Check("_Z1aIiEvi", "void a<int>(int)");
  Check("_ZN3BoxIiE4readIiEEiv", "int Box<int>::read<int>()");
  Check("_ZN3BoxIiEC1IdEET_", "Box<int>::Box<double>(double)");
  Check("_Z2idIiET_S0_", "int id<int>(int)");
  Check("_Z4sendIicET0_T_S0_S1_", "char send<int, char>(int, char, int)");
  Check("_Z1fIiiEvT_T0_S0_S1_", "void f<int, int>(int, int, int, int)");
  Check("_ZN2io4readIiEET_RKS1_", "int io::read<int>(int const&)");
  Check("_Z1fIiE3BoxIT_ES2_", "Box<int> f<int>(Box<int>)");
  Check("_Z1fILi1EEvv", "void f<1>()");
  Check("_Z4drawILN2io4ToneE2EEvv", "void draw<(io::Tone)2>()");
  Check("_Z1fIL4Mode0ELS0_n2EEvS0_", "void f<(Mode)0, (Mode)-2>(Mode)");
  Check("_Z1fILN3BoxIiE4ModeEn3EEvv", "void f<(Box<int>::Mode)-3>()");
  Check("_Z1fIJL4Mode1ELS0_2EEEvv", "void f<(Mode)1, (Mode)2>()");
  Check("_Z3oneITnDaLi3EEiv", "int one<3>()");
  Check("_Z3seqITnDaLi1ETpTnDaJLi2ELi3EEEiv", "int seq<1, 2, 3>()");
  Check("_Z4zeroITpTnDaJEEiv", "int zero<>()");
  Check("_ZN6render5countITpTnDaJLc65ELsn2ELNS_5LevelEn9ELS1_7EEEEiv",
        "int render::count<(char)65, (short)-2, (render::Level)-9, (render::Level)7>()");
  for (auto name : {"_Z1fITnDaiEvv", "_Z1fITpTnDaLi1EEvv", "_Z1fITnDaJLi1EEEvv",
                    "_Z1fITpTnDaJLi1EiEEvv", "_ZN3BoxITnDaLi1EE4readEv", "_Z1fITnDaLi1EEvT_"})
    Check(name);
  Check("_Z1fILc65ELan1ELh1ELs2ELt3ELw4ELDs5ELDi6ELDu7EEvv",
        "void f<(char)65, (signed char)-1, (unsigned char)1, (short)2, (unsigned short)3, "
        "(wchar_t)4, (char16_t)5, (char32_t)6, (char8_t)7>()");
  for (auto name : {"_Z1fIL4ModeEEvv", "_Z1fIL4Moden0EEvv", "_Z1fIL4Mode01EEvv", "_Z1fIL4Mode2Evv",
                    "_Z1fIL4Mode2EEvT_", "_Z1fIL4Mode2EEvS1_", "_Z1fIPiLS0_1EEvv", "_Z1fILPi1EEvv",
                    "_Z1fILhn1EEvv", "_Z1fILtn1EEvv", "_Z1fILDun1EEvv", "_Z1fILDn1EEvv"})
    Check(name);
  Check("_Z1fIvET_v", "void f<void>()");
  Check("_Z1fIRiEvOT_", "void f<int&>(int&)");
  Check("_Z1fIOiEvRT_", "void f<int&&>(int&)");
  Check("_Z1fIJEEvDpT_", "void f<>()");
  Check("_Z1fIJidEEvPFvDpT_ES3_S1_", "void f<int, double>(void (*)(int, double), void (*)(int, double), int, double)");
  Check("_Z1fIJidEEvPFvDpRKT_ES5_", "void f<int, double>(void (*)(int const&, double const&), void (*)(int const&, double const&))");
  Check("_Z1fIJiEEvPFvDpT_EPKcS5_", "void f<int>(void (*)(int), char const*, char const*)");
  Check("_Z1fIJidEEvPFvDpT_EDpS0_", "void f<int, double>(void (*)(int, double), int, double)");
  Check("_Z1fIJiEEvPFvDpRKT_EDpRS1_DpS2_", "void f<int>(void (*)(int const&), int const&, int const&)");
  Check("_Z1fIJEEvPFvDpT_EPFvvES3_S5_", "void f<>(void (*)(), void (*)(), void (*)(), void (*)())");
  Check("_Z1fIJidEEvDpT_c", "void f<int, double>(int, double, char)");
  Check("_Z1fIJEEvPFvDpT_ES3_", "void f<>(void (*)(), void (*)())");
  Check("_Z1fIJEEvPFvDpT_cEDpT_d", "void f<>(void (*)(char), double)");
  Check("_Z1fIJEEvPFvicDpT_Ed", "void f<>(void (*)(int, char), double)");
  Check("_Z1fIJiEEvPFvDpRKT_ERKiS7_", "void f<int>(void (*)(int const&), int const&, int const&)");
  for (auto name : {"_Z1fIJidEEvPFvDpT_ES0_", "_Z1fIJidEEvPFvDpT_EPS1_",
                    "_Z1fIJidEEvPFvDpT_ES4_", "_Z1fIJiEEvPFvDpRKT_ES2_",
                    "_Z1fIJiEEvPFvDpRKT_EDpRS2_", "_Z1fIJiEEvPFvDpRKT_EDpRKS1_",
                    "_Z1fIJidEEvPFvDpT_", "_Z1fIJLi1EEEvPFvDpT_E", "_Z1fIJidEEvPFDpT_vE"})
    Check(name);
  Check("_Z1fIiJEEvT_DpT0_", "void f<int>(int)");
  Check("_Z1fIJidEcEvT0_DpT_", "void f<int, double, char>(char, int, double)");
  Check("_Z1fIJRiOiEEvDpRT_", "void f<int&, int&&>(int&, int&)");
  Check("_Z1fIJKiEEvDpRKT_", "void f<int const>(int const&)");
  Check("_Z1fIJRiOiPKcEEvDpOT_", "void f<int&, int&&, char const*>(int&, int&&, char const*&&)");
  Check("_Z1fIJidEEvDpRKT_", "void f<int, double>(int const&, double const&)");
  Check("_Z1fIJPFivEEEvDpOT_", "void f<int (*)()>(int (*&&)())");
  Check("_Z1fIJLi1ELi2EEEvv", "void f<1, 2>()");
  Check("_Z1f3BoxIJidEE", "f(Box<int, double>)");
  Check("_Z1fIJ3BoxIJidEES1_EEvDpT_", "void f<Box<int, double>, Box<int, double> >(Box<int, double>, Box<int, double>)");
  for (auto name : {"_Z1fIJiEvDpT_", "_Z1fIJiEEvT_", "_Z1fIiEvDpT_", "_Z1fIJiEEvDpT0_",
                    "_Z1fIJiEEvDp", "_Z1fIJvEEvDpT_", "_Z1fIJLi1EEEvDpT_", "_Z1fIJJiEEEvDpT_"})
    Check(name);
  Check("_ZplI3BoxET_RKS1_S3_", "Box operator+<Box>(Box const&, Box const&)");
  Check("_Z1fIiiiiiiiiiiidET10_v", "double f<int, int, int, int, int, int, int, int, int, int, int, double>()");
  Check("_Z1fIKvEvT_");
  Check("_ZN3BoxclIiE4nextEv");
  for (auto name : {"_Z1aIiEv", "_Z1aIiE", "_Z1aIiET0_v", "_Z1aIiEvT00_", "_Z1aIiEvTA_",
                    "_Z1aIiEvT18446744073709551615_", "_Z1aILi1EET_v", "_Z1aIT_Evv", "_Z1aT_",
                    "_Z1aIiEvS_", "_Z1aIvEvT_", "_Z1aIRiEvPT_", "_ZN3BoxIiE4readIiEEi"})
    Check(name);
  Check("_ZN3BoxIiEC1Ev", "Box<int>::Box()");
  Check("_ZN3BoxIiED1Ev", "Box<int>::~Box()");
  Check("_ZN3BoxIiE4pushERKS0_", "Box<int>::push(Box<int> const&)");
  Check("_Z4takeSt6vectorIiSaIiEE", "take(std::vector<int, std::allocator<int> >)");
  Check("_Z4take3BoxIS_IiEE", "take(Box<Box<int> >)");
  Check("_Z1f3BoxIiES_IdES0_S1_", "f(Box<int>, Box<double>, Box<int>, Box<double>)");
  Check("_ZN2io3BoxIiE3fooENS_4ViewIKcEE", "io::Box<int>::foo(io::View<char const>)");
  Check("_Z1fSbIcSt11char_traitsIcESaIcEE", "f(std::basic_string<char, std::char_traits<char>, std::allocator<char> >)");
  Check("_Z1f3BoxIivE", "f(Box<int, void>)");
  Check("_ZNSaIcEC1Ev", "std::allocator<char>::allocator()");
  Check("_ZNSs4sizeEv", "std::string::size()");
  Check("_ZNSsC2ERKSsS0_", "std::basic_string<char, std::char_traits<char>, std::allocator<char> >::basic_string(std::string const&, std::string const&)");
  Check("_ZNSiC1IPiEET_S0_", "std::basic_istream<char, std::char_traits<char> >::basic_istream<int*>(int*, int*)");
  Check("_ZNSoC2ERSd", "std::basic_ostream<char, std::char_traits<char> >::basic_ostream(std::iostream&)");
  Check("_ZTv0_n8_NSdD1Ev", "virtual thunk to std::basic_iostream<char, std::char_traits<char> >::~basic_iostream()");
  Check("_ZGTt1fi", "transaction clone for f(int)");
  Check("_ZGTn1fIPFivEET_v", "non-transaction clone for int (*f<int (*)()>())()");
  Check("_ZGTtThn8_N3Box3runEv", "transaction clone for non-virtual thunk to Box::run()");
  Check("_ZGTtNK3BoxD1Ev", "transaction clone for Box::~Box() const");
  Check("_ZGTnN3BoxC2Ev", "non-transaction clone for Box::Box()");
  for (auto name : {"_ZGT", "_ZGTt", "_ZGTn1f", "_ZGTs1fi", "_ZGTtNK3BoxD1Ei",
                    "_ZGTtNK3BoxC1Ev", "_ZNK3BoxD1Ev", "_ZNStD1Ev", "_ZNSsC1ES_",
                    "_ZNSiD1Ei", "_ZNSoC2E", "_ZNSdC1IEv"}) Check(name);
  Check("_Z1f3BoxILin3ELj42ELm7ELb1ELx6ELy9EE", "f(Box<-3, 42u, 7ul, true, 6ll, 9ull>)");
  Check("_Z1f3BoxIiLb0EES0_", "f(Box<int, false>, Box<int, false>)");
  for (auto name : {"_Z1f3BoxILb2EE", "_Z1f3BoxILin0EE", "_Z1f3BoxILm01EE", "_Z1f3BoxILjn2EE",
                    "_Z1f3BoxILiEE", "_Z1f3BoxILi1E", "_Z1fLi2E", "_ZNSaD1Ev"})
    Check(name);
  for (auto name : {"_Z1f3BoxIE", "_Z1f3BoxIi", "_Z1f3BoxIiES_", "_Z1fSa", "_Z1fSbIE",
                    "_Z1fSaIRvE", "_Z1f3BoxIS0_E", "_Z1f3BoxIiES0_IdE", "_Z1f3BoxIivEE",
                    "_ZN3BoxIiEEv", "_Z1f3BoxIKiES0_"})
    Check(name);
  Check("_Z1fDuDsDiDn", "f(char8_t, char16_t, char32_t, decltype(nullptr))");
  Check("_Z1fPKDsS0_", "f(char16_t const*, char16_t const*)");
  Check("_Z1fSsSiSoSd", "f(std::string, std::istream, std::ostream, std::iostream)");
  Check("_Z1fRKSsS0_", "f(std::string const&, std::string const&)");
  Check("_Zli4_leny", "operator\"\" _len(unsigned long long)");
  Check("_ZN2ioli3_idEPKcm", "io::operator\"\" _id(char const*, unsigned long)");
  for (auto name : {"_Z1fDsS_", "_Z1fSsS_", "_Z1fD", "_Z1fSc", "_Zli0v", "_Zli4_uv",
                    "_ZN2ioli3_id4nextEv", "_ZNK2ioli3_idEv"})
    Check(name);
  Check("_Znwm", "operator new(unsigned long)");
  Check("_ZdaPv", "operator delete[](void*)");
  Check("_ZNK3BoxixEm", "Box::operator[](unsigned long) const");
  Check("_ZN3BoxaSERKS_", "Box::operator=(Box const&)");
  Check("_ZlsR3LogRK3Box", "operator<<(Log&, Box const&)");
  Check("_ZNK3BoxcvbEv", "Box::operator bool() const");
  Check("_ZN3BoxcvRKS_Ev", "Box::operator Box const&()");
  Check("_Z4readB3devB2v2v", "read[abi:dev][abi:v2]()");
  Check("_ZN3BoxB3devC1ERKS_", "Box[abi:dev]::Box(Box[abi:dev] const&)");
  Check("_ZNK3BoxclB2v2Ei", "Box::operator()[abi:v2](int) const");
  Check("_ZThn16_N3BoxD1Ev", "non-virtual thunk to Box::~Box()");
  Check("_ZTv0_n24_NK3Box4readEv", "virtual thunk to Box::read() const");
  Check("_ZTchn8_v0_n32_N3Box4copyEv", "covariant return thunk to Box::copy()");
  for (auto name : {"_Zcviv", "_ZN3BoxcviEi", "_ZN3BoxcvEv", "_ZN3Boxcl3badEv",
                    "_Zdl", "_Z1fBv", "_Z1fB0v", "_Z1fB2\nav", "_Z1fB3ab",
                    "_ZThn_N3BoxD1Ev", "_ZTh01_N3BoxD1Ev", "_ZTv0_N3BoxD1Ev",
                    "_ZTch0_N3BoxD1Ev", "_ZTh0_3foov", "_ZTh0_Th0_N3BoxD1Ev"})
    Check(name);
  Check("_ZNK4work4Node4readEPKcm", "work::Node::read(char const*, unsigned long) const");
  Check("_ZNVR3Box4tickERKi", "Box::tick(int const&) volatile &");
  Check("_Z4takeON2io6BufferEPKPi", "take(io::Buffer&&, int* const*)");
  Check("_ZSt5flushPv", "std::flush(void*)");
  Check("_ZN3BoxC2Eib", "Box::Box(int, bool)");
  Check("_ZN2io3BoxD0Ev", "io::Box::~Box()");
  Check("_Z3logPKcz", "log(char const*, ...)");
  Check("_Z4sendPKcS0_", "send(char const*, char const*)");
  Check("_Z3Box3BoxS_", "Box(Box, Box)");
  Check("_Z1fPKvRS_");
  Check("_ZN2io3BoxC1ERKS0_", "io::Box::Box(io::Box const&)");
  Check("_ZNK2io3Box4readERKNS_4FileES3_", "io::Box::read(io::File const&, io::File const&) const");
  Check("_Z4copyN2io3BoxENS_4FileES0_S1_", "copy(io::Box, io::File, io::Box, io::File)");
  Check("_Z4pairPViRS_S0_", "pair(int volatile*, int volatile&, int volatile*)");
  Check("_Z1fPVKiS0_", "f(int const volatile*, int const volatile*)");
  Check("_Z1fPiPS_S0_", "f(int*, int**, int**)");
  Check("_Z1fSt9exceptionS_", "f(std::exception, std::exception)");
  Check("_Z1fO3BoxS0_", "f(Box&&, Box&&)");
  Check("_Z1fPPPPPPPPPPPPiSA_", "f(int************, int************)");
  Check("_Z1fPPPPPPPPPPPPiSa_");
  Check("_Z1f" + std::string(38, 'P') + "iS10_",
        "f(int" + std::string(38, '*') + ", int" + std::string(38, '*') + ")");
  for (auto name : {"_Z1fiS_", "_Z1fPiS0_", "_Z1fPiS", "_Z1fPiS00_", "_Z1fPiaSa_",
                    "_Z1fPiSZZZZZZZZZZZZZZZZZZZZZZ_", "_Z1fPiNS_3BoxE", "_Z1fRiPS_",
                    "_Z1fRiOS_", "_Z1fPKiKS_", "_Z1fPKiS_", "_Z1fPKiPKS_", "_Z1fPiS_-"})
    Check(name);
  for (auto name : {"walk", "_Z", "_Z4walk", "_Z04walkv", "_Z0v", "_Z18446744073709551616av",
                    "_Z7shortv", "_ZN4walkEv", "_ZN2io3BoxD0Ei", "_ZNK3BoxC1Ev", "_Z1aR",
                    "_Z1aKKi", "_Z1aPRi", "_Z1aRv", "_Z1aiv", "_Z1azi", "_Z1av.cold", "_Z1aS_",
                    "_Z3a\nbv", "_Z3a/bv", "_Z3a\"bv", "_ZN2io3Boxv"})
    Check(name);
  for (auto n : {200, 201, 402, 804, 65536}) {
    std::string local = "_Z" + std::string(n, 'Z') + "1fv", shown = "f()";
    for (int i = 0; i < n; ++i) {
      local += "EN1A1gEv";
      shown += "::A::g()";
    }
    Check(local, shown);
    local.pop_back();
    Check(local);
    std::string closures = "_Z1f", display = "f(";
    for (int i = 0; i < n; ++i) {
      closures += "Ul";
      display += "{lambda(";
    }
    closures += 'i';
    display += "int";
    for (int i = 0; i < n; ++i) {
      closures += "E_";
      display += ")#1}";
    }
    Check(closures, display + ")");
    closures.pop_back();
    Check(closures);
    std::string members = "_Z1fM1A", fields = "f(int A::*";
    for (int i = 1; i < n; ++i) {
      members += "MS_";
      fields += " A::*";
    }
    Check(members);
    Check(members + "i", fields + ")");
    std::string array = "_Z1fR", dimensions = "f(int (&) ";
    for (int i = 0; i < n; ++i) {
      array += "A2_";
      dimensions += "[2]";
    }
    Check(array);
    Check(array + "i", dimensions + ")");
    std::string values = "_Z1fIL4Mode0E", displayed = "void f<(Mode)0";
    for (int i = 1; i < n; ++i) {
      values += "LS0_n1E";
      displayed += ", (Mode)-1";
    }
    Check(values + "LS0_");
    Check(values + "EvS0_", displayed + ">(Mode)");
    std::string packed = "_Z1fIJ" + std::string(n, 'i');
    std::string arguments = "int", references = "int&&";
    for (int i = 1; i < n; ++i) {
      arguments += ", int";
      references += ", int&&";
    }
    Check(packed + "EvDpOT_");
    Check(packed + "EEvDpOT_", "void f<" + arguments + ">(" + references + ")");
    Check(packed + "EEvPFvDpOT_ES4_", "void f<" + arguments + ">(void (*)(" + references +
          "), void (*)(" + references + "))");
    std::string callback = "_Z1f", declaration = "f(";
    for (int i = 0; i < n; ++i) {
      callback += "PFv";
      declaration += "void (*)(";
    }
    callback += "i" + std::string(n - 1, 'E');
    Check(callback);
    Check(callback + "E", declaration + "int" + std::string(n + 1, ')'));
    std::string signature = "_Z1fI" + std::string(n, 'i') + "dET" + std::to_string(n - 1) + "_v";
    std::string returned = "double f<";
    for (int i = 0; i < n; ++i) returned += "int, ";
    Check(signature, returned + "double>()");
    std::string nested = "_Z1f1AI", spelling = "f(A<";
    for (int i = 1; i < n; ++i) {
      nested += "S_I";
      spelling += "A<";
    }
    nested += 'i';
    spelling += "int>";
    for (int i = 1; i < n; ++i) {
      nested += 'E';
      spelling += " >";
    }
    Check(nested);
    Check(nested + "E", spelling + ")");
    const std::string prefix(n, 'P');
    Check("_Z1a" + prefix + "i", "a(int" + std::string(n, '*') + ")");
    Check("_Z1a" + prefix);
    {
      std::string repeated = "_Z1fPi", expected = "f(int*";
      for (int i = 0; i < n; ++i) {
        repeated += "S_";
        expected += ", int*";
      }
      Check(repeated, expected + ")");
      Check(repeated + "S1_");
    }
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
