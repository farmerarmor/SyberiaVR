#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
namespace syberia {
static std::string Hash(const std::filesystem::path& file){
    BCRYPT_ALG_HANDLE algorithm{};BCRYPT_HASH_HANDLE hash{};DWORD objectSize{},used{};std::string result;
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return {};
    BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,(PUCHAR)&objectSize,sizeof(objectSize),&used,0);std::vector<unsigned char> object(objectSize),buffer(1024*1024);unsigned char digest[32]{};
    if(BCryptCreateHash(algorithm,&hash,object.data(),objectSize,nullptr,0,0)>=0){
        std::ifstream input(file,std::ios::binary);bool ok=input.good();while(ok&&input){input.read((char*)buffer.data(),buffer.size());auto n=input.gcount();if(n&&BCryptHashData(hash,buffer.data(),(ULONG)n,0)<0)ok=false;}
        if(ok&&BCryptFinishHash(hash,digest,sizeof(digest),0)>=0){char hex[3];for(auto b:digest){sprintf_s(hex,"%02X",b);result+=hex;}}
        BCryptDestroyHash(hash);
    }BCryptCloseAlgorithmProvider(algorithm,0);return result;
}
inline bool Supported(const std::filesystem::path& exe){return !_wcsicmp(exe.filename().c_str(),L"SyberiaHD.exe")&&Hash(exe)=="D0D1ED7DEC8AD205A20F5B065D1AB21AEA119B80734EEF7719139F737DAF763C";}
}
