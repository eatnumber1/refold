// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes the place of dng_xmp_sdk.cpp of Adobe's DNG SDK, which needs another
// library of theirs. A DNG that is made with it has no XMP, which refold does
// not look at.
#include "dng_auto_ptr.h"
#include "dng_memory.h"
#include "dng_string.h"
#include "dng_string_list.h"
#include "dng_xmp_sdk.h"

const char *XMP_NS_TIFF = "tiff";
const char *XMP_NS_EXIF = "exif";
const char *XMP_NS_PHOTOSHOP = "photoshop";
const char *XMP_NS_XAP = "xap";
const char *XMP_NS_XAP_RIGHTS = "xap-rights";
const char *XMP_NS_DC = "dc";
const char *XMP_NS_XMP_NOTE = "note";
const char *XMP_NS_MM = "mm";
const char *XMP_NS_CRS = "crs";
const char *XMP_NS_CRSS = "crss";
const char *XMP_NS_LCP = "lcp";
const char *XMP_NS_AUX = "aux";
const char *XMP_NS_IPTC = "iptc";
const char *XMP_NS_IPTC_EXT = "iptc-ext";
const char *XMP_NS_CRX = "crx";
const char *XMP_NS_DNG = "dng";

class dng_xmp_private {};

dng_xmp_sdk::dng_xmp_sdk() : fPrivate(nullptr) {}
dng_xmp_sdk::dng_xmp_sdk(const dng_xmp_sdk &) : fPrivate(nullptr) {}
dng_xmp_sdk::~dng_xmp_sdk() {}
void dng_xmp_sdk::InitializeSDK(dng_xmp_namespace *, const char *) {}
void dng_xmp_sdk::TerminateSDK() {}
bool dng_xmp_sdk::HasMeta() const { return false; }
void *dng_xmp_sdk::GetPrivateMeta() { return nullptr; }
void dng_xmp_sdk::Parse(dng_host &, const char *, uint32) {}
bool dng_xmp_sdk::Exists(const char *, const char *) const { return false; }
void dng_xmp_sdk::AppendArrayItem(const char *, const char *, const char *,
                                  bool, bool) {}
int32 dng_xmp_sdk::CountArrayItems(const char *, const char *) const {
  return 0;
}
bool dng_xmp_sdk::HasNameSpace(const char *) const { return false; }
void dng_xmp_sdk::Remove(const char *, const char *) {}
void dng_xmp_sdk::RemoveProperties(const char *) {}
bool dng_xmp_sdk::IsEmptyString(const char *, const char *) { return false; }
bool dng_xmp_sdk::IsEmptyArray(const char *, const char *) { return false; }
void dng_xmp_sdk::ComposeArrayItemPath(const char *, const char *, int32,
                                       dng_string &) const {}
void dng_xmp_sdk::ComposeStructFieldPath(const char *, const char *,
                                         const char *, const char *,
                                         dng_string &) const {}
bool dng_xmp_sdk::GetNamespacePrefix(const char *, dng_string &) const {
  return false;
}
bool dng_xmp_sdk::GetString(const char *, const char *, dng_string &) const {
  return false;
}
void dng_xmp_sdk::ValidateStringList(const char *, const char *) {}
bool dng_xmp_sdk::GetStringList(const char *, const char *,
                                dng_string_list &) const {
  return false;
}
bool dng_xmp_sdk::GetAltLangDefault(const char *, const char *,
                                    dng_string &) const {
  return false;
}
bool dng_xmp_sdk::GetStructField(const char *, const char *, const char *,
                                 const char *, dng_string &) const {
  return false;
}
void dng_xmp_sdk::Set(const char *, const char *, const char *) {}
void dng_xmp_sdk::SetString(const char *, const char *, const dng_string &) {}
void dng_xmp_sdk::SetStringList(const char *, const char *,
                                const dng_string_list &, bool) {}
void dng_xmp_sdk::SetAltLangDefault(const char *, const char *,
                                    const dng_string &) {}
void dng_xmp_sdk::SetStructField(const char *, const char *, const char *,
                                 const char *, const char *) {}
void dng_xmp_sdk::DeleteStructField(const char *, const char *, const char *,
                                    const char *) {}
dng_memory_block *dng_xmp_sdk::Serialize(dng_memory_allocator &, bool, uint32,
                                         uint32, bool, bool) const {
  return nullptr;
}
void dng_xmp_sdk::PackageForJPEG(dng_memory_allocator &,
                                 AutoPtr<dng_memory_block> &,
                                 AutoPtr<dng_memory_block> &,
                                 dng_string &) const {}
void dng_xmp_sdk::MergeFromJPEG(const dng_xmp_sdk *) {}
void dng_xmp_sdk::ReplaceXMP(dng_xmp_sdk *) {}
bool dng_xmp_sdk::IteratePaths(IteratePathsCallback *, void *, const char *,
                               const char *) {
  return true;
}
