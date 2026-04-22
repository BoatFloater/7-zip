// JamHandler.cpp

#include "StdAfx.h"

#include "../../../C/CpuArch.h"

#include "../../Common/ComTry.h"
#include "../../Common/MyVector.h"
#include "../../Common/StringConvert.h"

#include "../../Windows/PropVariant.h"

#include "../Common/LimitedStreams.h"
#include "../Common/ProgressUtils.h"
#include "../Common/RegisterArc.h"
#include "../Common/StreamUtils.h"

#include "../Compress/CopyCoder.h"

#include "Common/ItemNameUtils.h"

using namespace NWindows;

namespace NArchive {
namespace NJam {

static const unsigned kNameSize = 12;
static const unsigned kMaxRecursionDepth = 256;
static const UInt32 kMaxCountLimit = 0x100000;

struct CItem
{
  AString Name;
  AString Path;
  UInt32 Offset;
  UInt32 Size;
  bool IsDir;
};


// ---------- Read ----------

static const Byte kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidOffset
};

static const Byte kArcProps[] =
{
  kpidPhySize
};


Z7_CLASS_IMP_CHandler_IInArchive_2(
    IInArchiveGetStream
  , IOutArchive
)
  CObjectVector<CItem> _items;
  CMyComPtr<IInStream> _stream;
  UInt64 _phySize;
  bool _isArc;

  HRESULT Open2(IInStream *stream);
  HRESULT ReadNode(IInStream *stream, const AString &pathPrefix, unsigned depth);
};


IMP_IInArchive_Props
IMP_IInArchive_ArcProps


static void ReadName(const Byte *p, AString &name)
{
  name.Empty();
  for (unsigned i = 0; i < kNameSize; i++)
  {
    const char c = (char)p[i];
    if (c == 0)
      break;
    name += c;
  }
}


HRESULT CHandler::ReadNode(IInStream *stream, const AString &pathPrefix, unsigned depth)
{
  if (depth > kMaxRecursionDepth)
    return S_FALSE;

  Byte buf[4];
  RINOK(ReadStream_FALSE(stream, buf, 4))
  const UInt32 fileCount = GetUi32(buf);
  if (fileCount > kMaxCountLimit)
    return S_FALSE;

  struct CFileEntry
  {
    char Name[kNameSize + 1];
    UInt32 Offset;
    UInt32 Size;
  };

  struct CFolderEntry
  {
    char Name[kNameSize + 1];
    UInt32 NodeOffset;
  };

  // Read file entries
  CRecordVector<CFileEntry> fileEntries;
  if (fileCount > 0)
  {
    for (UInt32 i = 0; i < fileCount; i++)
    {
      Byte entryBuf[kNameSize + 8];
      RINOK(ReadStream_FALSE(stream, entryBuf, kNameSize + 8))
      CFileEntry fe;
      AString name;
      ReadName(entryBuf, name);
      memset(fe.Name, 0, sizeof(fe.Name));
      for (unsigned j = 0; j < name.Len() && j < kNameSize; j++)
        fe.Name[j] = name[j];
      fe.Offset = GetUi32(entryBuf + kNameSize);
      fe.Size = GetUi32(entryBuf + kNameSize + 4);
      fileEntries.Add(fe);

      const UInt64 endPos = (UInt64)fe.Offset + fe.Size;
      if (endPos > _phySize)
        _phySize = endPos;
    }
  }

  // Read folder count
  RINOK(ReadStream_FALSE(stream, buf, 4))
  const UInt32 folderCount = GetUi32(buf);
  if (folderCount > kMaxCountLimit)
    return S_FALSE;

  // Read folder entries
  CRecordVector<CFolderEntry> folderEntries;
  for (UInt32 i = 0; i < folderCount; i++)
  {
    Byte entryBuf[kNameSize + 4];
    RINOK(ReadStream_FALSE(stream, entryBuf, kNameSize + 4))
    CFolderEntry fe;
    AString name;
    ReadName(entryBuf, name);
    memset(fe.Name, 0, sizeof(fe.Name));
    for (unsigned j = 0; j < name.Len() && j < kNameSize; j++)
      fe.Name[j] = name[j];
    fe.NodeOffset = GetUi32(entryBuf + kNameSize);
    folderEntries.Add(fe);
  }

  // Add file items
  for (UInt32 i = 0; i < fileCount; i++)
  {
    CItem item;
    item.Name = fileEntries[i].Name;
    item.Path = pathPrefix + item.Name;
    item.Offset = fileEntries[i].Offset;
    item.Size = fileEntries[i].Size;
    item.IsDir = false;
    _items.Add(item);
  }

  // Add folder items and recurse
  for (UInt32 i = 0; i < folderCount; i++)
  {
    CItem item;
    item.Name = folderEntries[i].Name;
    item.Path = pathPrefix + item.Name;
    item.Offset = 0;
    item.Size = 0;
    item.IsDir = true;
    _items.Add(item);

    RINOK(InStream_SeekSet(stream, folderEntries[i].NodeOffset))
    AString subPrefix = pathPrefix;
    subPrefix += folderEntries[i].Name;
    subPrefix += '/';
    RINOK(ReadNode(stream, subPrefix, depth + 1))
  }

  return S_OK;
}


HRESULT CHandler::Open2(IInStream *stream)
{
  Byte sig[4];
  RINOK(ReadStream_FALSE(stream, sig, 4))
  if (sig[0] != 'L' || sig[1] != 'J' || sig[2] != 'A' || sig[3] != 'M')
    return S_FALSE;
  _isArc = true;
  _phySize = 4;
  return ReadNode(stream, AString(), 0);
}


Z7_COM7F_IMF(CHandler::Open(IInStream *inStream,
    const UInt64 * /* maxCheckStartPosition */,
    IArchiveOpenCallback * /* openArchiveCallback */))
{
  COM_TRY_BEGIN
  Close();
  try
  {
    if (Open2(inStream) != S_OK)
      return S_FALSE;
    _stream = inStream;
  }
  catch(...) { return S_FALSE; }
  return S_OK;
  COM_TRY_END
}


Z7_COM7F_IMF(CHandler::Close())
{
  _isArc = false;
  _phySize = 0;
  _items.Clear();
  _stream.Release();
  return S_OK;
}


Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = _items.Size();
  return S_OK;
}


Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidPhySize: prop = _phySize; break;
    case kpidErrorFlags:
    {
      UInt32 v = 0;
      if (!_isArc) v |= kpv_ErrorFlags_IsNotArc;
      prop = v;
      break;
    }
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}


Z7_COM7F_IMF(CHandler::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  const CItem &item = _items[index];
  switch (propID)
  {
    case kpidPath:
      prop = (const wchar_t *)NItemName::GetOsPath_Remove_TailSlash(
          MultiByteToUnicodeString(item.Path, CP_OEMCP));
      break;
    case kpidIsDir:
      prop = item.IsDir;
      break;
    case kpidSize:
    case kpidPackSize:
      if (!item.IsDir)
        prop = (UInt64)item.Size;
      break;
    case kpidOffset:
      if (!item.IsDir)
        prop = (UInt64)item.Offset;
      break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}


Z7_COM7F_IMF(CHandler::Extract(const UInt32 *indices, UInt32 numItems,
    Int32 testMode, IArchiveExtractCallback *extractCallback))
{
  COM_TRY_BEGIN
  const bool allFilesMode = (numItems == (UInt32)(Int32)-1);
  if (allFilesMode)
    numItems = _items.Size();
  if (numItems == 0)
    return S_OK;

  UInt64 totalSize = 0;
  UInt32 i;
  for (i = 0; i < numItems; i++)
  {
    const CItem &item = _items[allFilesMode ? i : indices[i]];
    if (!item.IsDir)
      totalSize += item.Size;
  }
  extractCallback->SetTotal(totalSize);

  UInt64 currentTotalSize = 0;

  CMyComPtr2_Create<ICompressCoder, NCompress::CCopyCoder> copyCoder;
  CMyComPtr2_Create<ICompressProgressInfo, CLocalProgress> lps;
  lps->Init(extractCallback, false);

  CMyComPtr2_Create<ISequentialInStream, CLimitedSequentialInStream> inStream;
  inStream->SetStream(_stream);

  for (i = 0;; i++)
  {
    lps->InSize = lps->OutSize = currentTotalSize;
    RINOK(lps->SetCur())
    if (i >= numItems)
      break;

    const UInt32 index = allFilesMode ? i : indices[i];
    const CItem &item = _items[index];
    const Int32 askMode = testMode ?
        NExtract::NAskMode::kTest :
        NExtract::NAskMode::kExtract;

    CMyComPtr<ISequentialOutStream> realOutStream;
    RINOK(extractCallback->GetStream(index, &realOutStream, askMode))

    if (!item.IsDir)
      currentTotalSize += item.Size;

    if (!testMode && !realOutStream)
      continue;
    RINOK(extractCallback->PrepareOperation(askMode))

    Int32 opRes = NExtract::NOperationResult::kOK;

    if (item.IsDir)
    {
      // nothing to extract for dirs
    }
    else
    {
      RINOK(InStream_SeekSet(_stream, item.Offset))
      inStream->Init(item.Size);
      RINOK(copyCoder.Interface()->Code(inStream, realOutStream, NULL, NULL, lps))
      if (copyCoder->TotalSize != item.Size)
        opRes = NExtract::NOperationResult::kDataError;
    }

    RINOK(extractCallback->SetOperationResult(opRes))
  }
  return S_OK;
  COM_TRY_END
}


Z7_COM7F_IMF(CHandler::GetStream(UInt32 index, ISequentialInStream **stream))
{
  COM_TRY_BEGIN
  const CItem &item = _items[index];
  if (item.IsDir)
    return S_FALSE;
  return CreateLimitedInStream(_stream, item.Offset, item.Size, stream);
  COM_TRY_END
}


// ---------- Write ----------


static void WriteName(Byte *p, const AString &name)
{
  memset(p, 0, kNameSize);
  for (unsigned i = 0; i < name.Len() && i < kNameSize; i++)
  {
    const char c = name[i];
    if ((Byte)c > 127)
      continue;
    p[i] = (Byte)c;
  }
}


struct CWriteItem
{
  AString Name;
  AString FullPath;
  UInt64 Size;
  bool IsDir;
  bool NewData;
  UInt32 IndexInArc;
  UInt32 IndexInClient;
};


struct CTreeFolder
{
  AString Name;
  CRecordVector<unsigned> FileIndices;   // indices into writeItems (files in this folder)
  CObjectVector<CTreeFolder> SubFolders;
};


static void BuildTree(CTreeFolder &root, const CObjectVector<CWriteItem> &items)
{
  for (unsigned i = 0; i < items.Size(); i++)
  {
    const CWriteItem &item = items[i];
    AString path = item.FullPath;

    // Split path into components
    CObjectVector<AString> parts;
    {
      AString cur;
      for (unsigned j = 0; j < path.Len(); j++)
      {
        const char c = path[j];
        if (c == '/' || c == '\\')
        {
          if (!cur.IsEmpty())
          {
            parts.Add(cur);
            cur.Empty();
          }
        }
        else
          cur += c;
      }
      if (!cur.IsEmpty())
        parts.Add(cur);
    }

    if (parts.IsEmpty())
      continue;

    // Navigate to target folder
    CTreeFolder *folder = &root;
    const unsigned nameIndex = item.IsDir ? parts.Size() : parts.Size() - 1;

    for (unsigned j = 0; j < nameIndex; j++)
    {
      const AString &part = parts[j];
      int found = -1;
      for (unsigned k = 0; k < folder->SubFolders.Size(); k++)
      {
        if (folder->SubFolders[k].Name == part)
        {
          found = (int)k;
          break;
        }
      }
      if (found < 0)
      {
        CTreeFolder sub;
        sub.Name = part;
        folder->SubFolders.Add(sub);
        found = (int)folder->SubFolders.Size() - 1;
      }
      folder = &folder->SubFolders[found];
    }

    if (!item.IsDir)
      folder->FileIndices.Add(i);
  }
}


static HRESULT WriteNode(
    ISequentialOutStream *outStream,
    IOutStream *seekStream,
    const CTreeFolder &node,
    const CObjectVector<CWriteItem> &items,
    CRecordVector<UInt64> &filePlaceholderPositions,
    UInt64 &pos)
{
  // Write file count
  {
    Byte buf[4];
    SetUi32(buf, (UInt32)node.FileIndices.Size());
    RINOK(WriteStream(outStream, buf, 4))
    pos += 4;
  }

  // Write file entries with placeholder offsets
  for (unsigned i = 0; i < node.FileIndices.Size(); i++)
  {
    const unsigned itemIndex = node.FileIndices[i];
    const CWriteItem &item = items[itemIndex];

    Byte entryBuf[kNameSize + 8];
    WriteName(entryBuf, item.Name);
    SetUi32(entryBuf + kNameSize, 0);     // placeholder: data offset
    SetUi32(entryBuf + kNameSize + 4, 0); // placeholder: data size
    filePlaceholderPositions[itemIndex] = pos + kNameSize;
    RINOK(WriteStream(outStream, entryBuf, kNameSize + 8))
    pos += kNameSize + 8;
  }

  // Write folder count
  {
    Byte buf[4];
    SetUi32(buf, (UInt32)node.SubFolders.Size());
    RINOK(WriteStream(outStream, buf, 4))
    pos += 4;
  }

  // Write folder entries with placeholder node offsets
  CRecordVector<UInt64> folderPlaceholderPositions;
  for (unsigned i = 0; i < node.SubFolders.Size(); i++)
  {
    const CTreeFolder &sub = node.SubFolders[i];
    Byte entryBuf[kNameSize + 4];
    WriteName(entryBuf, sub.Name);
    SetUi32(entryBuf + kNameSize, 0); // placeholder: node offset
    folderPlaceholderPositions.Add(pos + kNameSize);
    RINOK(WriteStream(outStream, entryBuf, kNameSize + 4))
    pos += kNameSize + 4;
  }

  // Write child folder nodes and backfill their offsets
  for (unsigned i = 0; i < node.SubFolders.Size(); i++)
  {
    const UInt64 nodeOffset = pos;

    // Backfill folder offset
    RINOK(seekStream->Seek((Int64)folderPlaceholderPositions[i], STREAM_SEEK_SET, NULL))
    {
      Byte buf[4];
      SetUi32(buf, (UInt32)nodeOffset);
      RINOK(WriteStream(outStream, buf, 4))
    }
    RINOK(seekStream->Seek((Int64)pos, STREAM_SEEK_SET, NULL))

    RINOK(WriteNode(outStream, seekStream, node.SubFolders[i],
        items, filePlaceholderPositions, pos))
  }

  return S_OK;
}


Z7_COM7F_IMF(CHandler::GetFileTimeType(UInt32 *type))
{
  *type = NFileTimeType::kUnix;
  return S_OK;
}


Z7_COM7F_IMF(CHandler::UpdateItems(ISequentialOutStream *outStream, UInt32 numItems, IArchiveUpdateCallback *callback))
{
  COM_TRY_BEGIN

  // Collect update items
  CObjectVector<CWriteItem> writeItems;

  for (UInt32 i = 0; i < numItems; i++)
  {
    Int32 newData;
    Int32 newProps;
    UInt32 indexInArc;

    RINOK(callback->GetUpdateItemInfo(i, &newData, &newProps, &indexInArc))

    CWriteItem wi;
    wi.NewData = IntToBool(newData);
    wi.IndexInArc = indexInArc;
    wi.IndexInClient = i;
    wi.IsDir = false;
    wi.Size = 0;

    if (IntToBool(newProps))
    {
      {
        NCOM::CPropVariant prop;
        RINOK(callback->GetProperty(i, kpidIsDir, &prop))
        if (prop.vt == VT_BOOL)
          wi.IsDir = (prop.boolVal != VARIANT_FALSE);
      }
      {
        NCOM::CPropVariant prop;
        RINOK(callback->GetProperty(i, kpidPath, &prop))
        if (prop.vt == VT_BSTR)
        {
          UString s = prop.bstrVal;
          NItemName::ReplaceSlashes_OsToUnix(s);
          UnicodeStringToMultiByte2(wi.FullPath, s, CP_OEMCP);
        }
      }
    }
    else
    {
      // Copy properties from existing archive
      if (indexInArc < _items.Size())
      {
        const CItem &oldItem = _items[indexInArc];
        wi.FullPath = oldItem.Path;
        wi.IsDir = oldItem.IsDir;
      }
    }

    if (IntToBool(newData))
    {
      NCOM::CPropVariant prop;
      RINOK(callback->GetProperty(i, kpidSize, &prop))
      if (prop.vt == VT_UI8)
        wi.Size = prop.uhVal.QuadPart;
    }
    else
    {
      // Copy size from existing archive
      if (indexInArc < _items.Size())
        wi.Size = _items[indexInArc].Size;
    }

    // Extract just the filename
    {
      int lastSlash = -1;
      for (unsigned j = 0; j < wi.FullPath.Len(); j++)
      {
        const char c = wi.FullPath[j];
        if (c == '/' || c == '\\')
          lastSlash = (int)j;
      }
      if (lastSlash >= 0)
        wi.Name = wi.FullPath.Ptr((unsigned)(lastSlash + 1));
      else
        wi.Name = wi.FullPath;
    }

    // Truncate name to kNameSize
    if (wi.Name.Len() > kNameSize)
      wi.Name.DeleteFrom(kNameSize);

    writeItems.Add(wi);
  }

  // Need seekable output
  CMyComPtr<IOutStream> seekStream;
  outStream->QueryInterface(IID_IOutStream, (void **)&seekStream);
  if (!seekStream)
    return E_NOTIMPL;

  // Build directory tree
  CTreeFolder root;
  BuildTree(root, writeItems);

  // Prepare placeholder position array
  CRecordVector<UInt64> filePlaceholderPositions;
  filePlaceholderPositions.ClearAndSetSize(writeItems.Size());
  for (unsigned i = 0; i < writeItems.Size(); i++)
    filePlaceholderPositions[i] = 0;

  // Write magic
  UInt64 pos = 0;
  {
    static const Byte magic[] = { 'L', 'J', 'A', 'M' };
    RINOK(WriteStream(outStream, magic, 4))
    pos += 4;
  }

  // Write directory tree (pass 1)
  RINOK(WriteNode(outStream, seekStream, root, writeItems,
      filePlaceholderPositions, pos))

  // Write file data (pass 2)
  CMyComPtr2_Create<ICompressCoder, NCompress::CCopyCoder> copyCoder;
  CMyComPtr2_Create<ICompressProgressInfo, CLocalProgress> lps;
  lps->Init(callback, true);

  for (unsigned i = 0; i < writeItems.Size(); i++)
  {
    const CWriteItem &wi = writeItems[i];
    if (wi.IsDir)
      continue;

    const UInt64 dataOffset = pos;

    if (wi.NewData)
    {
      CMyComPtr<ISequentialInStream> fileStream;
      RINOK(callback->GetStream(wi.IndexInClient, &fileStream))
      if (fileStream)
      {
        // Ensure we're at the right position
        RINOK(seekStream->Seek((Int64)pos, STREAM_SEEK_SET, NULL))
        RINOK(copyCoder.Interface()->Code(fileStream, outStream, NULL, NULL, lps))
        pos += copyCoder->TotalSize;
      }
      RINOK(callback->SetOperationResult(NExtract::NOperationResult::kOK))
    }
    else
    {
      // Copy from existing archive
      if (_stream && wi.IndexInArc < _items.Size())
      {
        const CItem &oldItem = _items[wi.IndexInArc];
        if (oldItem.Size > 0)
        {
          CMyComPtr2_Create<ISequentialInStream, CLimitedSequentialInStream> inStream;
          inStream->SetStream(_stream);
          RINOK(InStream_SeekSet(_stream, oldItem.Offset))
          inStream->Init(oldItem.Size);
          RINOK(seekStream->Seek((Int64)pos, STREAM_SEEK_SET, NULL))
          RINOK(copyCoder.Interface()->Code(inStream, outStream, NULL, NULL, lps))
          pos += copyCoder->TotalSize;
        }
      }
    }

    // Backfill data offset and size
    {
      RINOK(seekStream->Seek((Int64)filePlaceholderPositions[i], STREAM_SEEK_SET, NULL))
      Byte buf[8];
      SetUi32(buf, (UInt32)dataOffset);
      SetUi32(buf + 4, (UInt32)(pos - dataOffset));
      RINOK(WriteStream(outStream, buf, 8))
      RINOK(seekStream->Seek((Int64)pos, STREAM_SEEK_SET, NULL))
    }
  }

  return S_OK;
  COM_TRY_END
}


// ---------- Registration ----------

API_FUNC_static_IsArc IsArc_Jam(const Byte *p, size_t size)
{
  if (size < 4)
    return k_IsArc_Res_NEED_MORE;
  if (p[0] != 'L' || p[1] != 'J' || p[2] != 'A' || p[3] != 'M')
    return k_IsArc_Res_NO;
  return k_IsArc_Res_YES;
}
}

static const Byte kSignature[] = { 'L', 'J', 'A', 'M' };

REGISTER_ARC_IO(
  "JAM", "jam", NULL, 0xE8,
  kSignature,
  0,
  0,
  0,
  IsArc_Jam)

}}
