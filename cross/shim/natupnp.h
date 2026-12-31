#pragma once
// Not part of the cross compiler's headers. The class id is empty, so that creating it fails and ports are not opened automatically.
#include <windows.h>
#include <unknwn.h>
#include <oaidl.h>
struct IStaticPortMapping : public IUnknown {};
struct IStaticPortMappingCollection : public IDispatch {
	virtual HRESULT STDMETHODCALLTYPE Add(long, BSTR, long, BSTR, VARIANT_BOOL, BSTR, IStaticPortMapping**) = 0;
	virtual HRESULT STDMETHODCALLTYPE Remove(long, BSTR) = 0;
};
struct IUPnPNAT : public IDispatch {
	virtual HRESULT STDMETHODCALLTYPE get_StaticPortMappingCollection(IStaticPortMappingCollection**) = 0;
};
struct UPnPNAT;
template<> inline const GUID& __mingw_uuidof<UPnPNAT>() { static const GUID none{}; return none; }
template<> inline const GUID& __mingw_uuidof<IUPnPNAT>() { static const GUID none{}; return none; }
