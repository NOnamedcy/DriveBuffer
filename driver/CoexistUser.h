#pragma once
#include "coexist.h"
#pragma comment(lib,"advapi32.lib")
/* 控制器和临时样本共用，内核还会用自己的卷目录句柄复核。 */
static DbPaging ReadPagingPlan() {
    const wchar_t key[]=L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    wchar_t current[4096]{},planned[4096]{};
    DWORD n=sizeof(current),m=sizeof(planned);
    DbPaging result{};
    if(RegGetValueW(HKEY_LOCAL_MACHINE,key,L"ExistingPageFiles",RRF_RT_REG_MULTI_SZ,nullptr,current,&n)!=ERROR_SUCCESS ||
       RegGetValueW(HKEY_LOCAL_MACHINE,key,L"PagingFiles",RRF_RT_REG_MULTI_SZ,nullptr,planned,&m)!=ERROR_SUCCESS ||
       n%2 || m%2 || !DbPagingPlan(current,n/2,planned,m/2,&result))throw std::runtime_error("paging-plan");
    if(result.maxMiB){
        WIN32_FIND_DATAW a{};
        // 使用精确的目录项查询，不申请分页文件句柄。
        HANDLE entry=FindFirstFileW(L"G:\\pagefile.sys",&a);
        if(entry==INVALID_HANDLE_VALUE)throw std::runtime_error("paging-directory");
        FindClose(entry);
        if(_wcsicmp(a.cFileName,L"pagefile.sys")||
           (a.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
           !DbPagingFits(&result,(DbU64(a.nFileSizeHigh)<<32)|a.nFileSizeLow))
            throw std::runtime_error("paging-size");
    }
    return result;
}
