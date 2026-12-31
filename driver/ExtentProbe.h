#pragma once
#include "witness.h"
/* 仅通过文件系统查询本次新建的独占样本。所有实际读写仍使用样本文件句柄。 */
static DbU64 ProbePage(HANDLE sample,wchar_t letter,DbU64 start,DbU64 length) {
    const std::wstring mount=std::wstring(1,letter)+L":\\";
    DWORD spc=0,sector=0,free=0,total=0,n=0;
    if(!GetDiskFreeSpaceW(mount.c_str(),&spc,&sector,&free,&total) || !spc || spc>128 ||
        (sector!=512&&sector!=4096))throw std::runtime_error("probe-cluster");
    DbU64 cluster=DbU64(spc)*sector;
    if(cluster<DB_PAGE || cluster%DB_PAGE)throw std::runtime_error("probe-cluster");
    // NTFS 使用卷内逻辑簇号，先确认普通单分区布局。此地址只用于匹配，绝不据此写裸盘。
    wchar_t fs[32]{};
    if(!GetVolumeInformationW(mount.c_str(),nullptr,0,nullptr,nullptr,nullptr,fs,32)||
       wcscmp(fs,L"NTFS"))throw std::runtime_error("probe-ntfs");
    BOOL ok;
    STARTING_VCN_INPUT_BUFFER input{};
    alignas(8) unsigned char result[4096]{};
    OVERLAPPED event{};
    event.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!event.hEvent)throw std::runtime_error("probe-event");
    ok=DeviceIoControl(sample,FSCTL_GET_RETRIEVAL_POINTERS,&input,sizeof(input),result,sizeof(result),&n,&event);
    if(!ok&&GetLastError()==ERROR_IO_PENDING)ok=GetOverlappedResult(sample,&event,&n,TRUE);
    CloseHandle(event.hEvent);
    const auto *r=reinterpret_cast<const RETRIEVAL_POINTERS_BUFFER*>(result);
    if(!ok||n<sizeof(RETRIEVAL_POINTERS_BUFFER)||!r->ExtentCount||r->StartingVcn.QuadPart!=0 ||
        r->Extents[0].NextVcn.QuadPart<1||r->Extents[0].Lcn.QuadPart<0)throw std::runtime_error("probe-range");
    const DbU64 lcn=DbU64(r->Extents[0].Lcn.QuadPart);
    if(lcn>length/cluster || start>0x7fffffffffffffffull || length>0x7fffffffffffffffull-start)
        throw std::runtime_error("probe-outside");
    const DbU64 position=start+lcn*cluster;
    if(position%DB_PAGE || !DbCovered(start,length,position,DB_PAGE))throw std::runtime_error("probe-outside");
    return position;
}
