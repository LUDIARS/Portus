#include <windows.h>
#include <wincrypt.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#pragma comment(lib,"crypt32.lib")
static std::string name(PCCERT_CONTEXT c, bool issuer){char b[256];CertGetNameStringA(c,CERT_NAME_SIMPLE_DISPLAY_TYPE,issuer?CERT_NAME_ISSUER_FLAG:0,nullptr,b,256);return b;}
int main(int,char**v){
	std::ifstream f(v[1]);std::string t{std::istreambuf_iterator<char>(f),{}};
	HCERTSTORE st=CertOpenStore(CERT_STORE_PROV_MEMORY,0,0,CERT_STORE_CREATE_NEW_FLAG,nullptr);PCCERT_CONTEXT leaf=nullptr;
	for(size_t p=0;(p=t.find("-----BEGIN CERT",p))!=std::string::npos;){size_t e=t.find("-----END CERTIFICATE-----",p)+25;std::string one=t.substr(p,e-p);p=e;DWORD n=0;CryptStringToBinaryA(one.c_str(),0,CRYPT_STRING_BASE64HEADER,nullptr,&n,0,0);std::vector<BYTE>d(n);CryptStringToBinaryA(one.c_str(),0,CRYPT_STRING_BASE64HEADER,d.data(),&n,0,0);
		PCCERT_CONTEXT c=CertCreateCertificateContext(X509_ASN_ENCODING,d.data(),n);printf("sent: %s <- %s\n",name(c,false).c_str(),name(c,true).c_str());if(!leaf)leaf=c;else CertAddCertificateContextToStore(st,c,CERT_STORE_ADD_ALWAYS,nullptr);}
	DWORD flag=strtoul(v[2],0,16);
	char su[]=szOID_PKIX_KP_SERVER_AUTH;LPSTR u[]={su};CERT_CHAIN_PARA w{};w.cbSize=sizeof w;w.RequestedUsage.Usage.cUsageIdentifier=1;w.RequestedUsage.Usage.rgpszUsageIdentifier=u;
	for(int i=0;i<2;i++){PCCERT_CHAIN_CONTEXT ch=nullptr;ULONGLONG a=GetTickCount64();BOOL ok=CertGetCertificateChain(nullptr,leaf,nullptr,st,&w,flag,nullptr,&ch);
		printf("flags %lx ok %d err %lx info %lx %llums chains %lu\n",flag,ok,ch->TrustStatus.dwErrorStatus,ch->TrustStatus.dwInfoStatus,GetTickCount64()-a,ch->cChain);
		for(DWORD k=0;k<ch->cChain;k++)for(DWORD j=0;j<ch->rgpChain[k]->cElement;j++){auto*e=ch->rgpChain[k]->rgpElement[j];printf("   %s <- %s err %lx\n",name(e->pCertContext,false).c_str(),name(e->pCertContext,true).c_str(),e->TrustStatus.dwErrorStatus);}
	}
}
