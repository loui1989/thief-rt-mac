#include <cctype>

#include <resstr.h>
#include <resbastm.h>
#include <growblk.h>
#include <allocapi.h>
#include <hashset.h>
#include <hshsttem.h>

#include <string>
#include <unordered_map>
#include <vector>
#include <cstdio>
#include <cstring>

#ifndef NO_DB_MEM
// Must be last header
#include <memall.h>
#include <dbmem.h>
#endif

// Nightdive's localization (Thief Gold Remastered's KEX engine): a string whose
// text is "$Key" is the localization file's Key -- The Tarnished Mirror's object
// names, the reworked missions' hints. The file: ResStringSetLocalization's
// (localization/loc_english.txt), lines of a key and its text, as
//    Key = "text"     $Key "text"     Key: "text"     Key text
// under headings that say whose they are, by the file's place in the game:
// [books/m21astro], [intrface/miss21/goals], [strings/objnames]. Each book has
// a $page_0 of its own, each mission a $text_0 (its first objective).
namespace
{
// ("heading\nkey", and a key alone: its text if it has one only, else empty)
std::unordered_map<std::string, std::string>* g_pLocalization = nullptr;

std::string LocKey(const char* s, size_t n)
{
	std::string k(s, n);
	for (auto& c : k)
		c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
	return k;
}
}

extern "C" void ResStringSetLocalization(const char* path)
{
	delete g_pLocalization;
	g_pLocalization = nullptr;
	FILE* f = path ? fopen(path, "rb") : nullptr;
	if (!f)
		return;
	g_pLocalization = new std::unordered_map<std::string, std::string>{};
	std::string section;
	char line[8192];
	while (fgets(line, sizeof(line), f))
	{
		const char* p = line;
		// (a UTF-8 file's mark)
		if (!strncmp(p, "\xEF\xBB\xBF", 3))
			p += 3;
		while (*p == ' ' || *p == '\t')
			++p;
		if (*p == '[')
		{
			const char* end = strchr(p, ']');
			section = end ? LocKey(p + 1, static_cast<size_t>(end - p - 1)) : "";
			continue;
		}
		if (*p == '"')
			++p;
		if (*p == '$')
			++p;
		const char* key = p;
		while (*p && (isalnum(static_cast<unsigned char>(*p)) || *p == '_' || *p == '.' || *p == '-'))
			++p;
		if (p == key)
			continue;
		const size_t keyLen = static_cast<size_t>(p - key);
		if (*p == '"')
			++p;
		while (*p == ' ' || *p == '\t' || *p == '=' || *p == ':' || *p == ',')
			++p;
		// ($key <ps4 ps5>: a console's)
		if (*p == '<')
			continue;
		std::string text;
		if (*p == '"')
		{
			for (++p; *p && *p != '"'; ++p)
			{
				if (*p == '\\' && p[1])
				{
					++p;
					text += *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
				}
				else
					text += *p;
			}
		}
		else
		{
			text = p;
			while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
				text.pop_back();
		}
		if (text.empty())
			continue;
		const std::string name = LocKey(key, keyLen);
		(*g_pLocalization)[section + '\n' + name] = text;
		const auto alone = g_pLocalization->emplace(name, text);
		if (!alone.second && alone.first->second != text)
			alone.first->second.clear();
	}
	fclose(f);
}

// The headings a file's strings may be under, nearest first: "intrface/miss21/
// goals" of ".../intrface/miss21/english/goals.str" (its language left out),
// then with less of its path.
static std::vector<std::string> ResStringSections(IRes* pRes, const char* pName)
{
	std::vector<std::string> out;
	if (!g_pLocalization)
		return out;
	char* pPath = nullptr;
	char* pVariant = nullptr;
	pRes->GetCanonPathName(&pPath);
	pRes->GetVariant(&pVariant);
	std::vector<std::string> parts;
	const auto add = [&parts](const char* s)
	{
		std::string part;
		for (; s; ++s)
		{
			if (*s && *s != '/' && *s != '\\')
			{
				part += static_cast<char>(tolower(static_cast<unsigned char>(*s)));
				continue;
			}
			if (!part.empty() && part != ".")
				parts.push_back(part);
			part.clear();
			if (!*s)
				break;
		}
	};
	add(pPath);
	std::string file = LocKey(pName, strlen(pName));
	const size_t slash = file.find_last_of("/\\");
	if (slash != std::string::npos)
		file.erase(0, slash + 1);
	const size_t dot = file.rfind('.');
	if (dot != std::string::npos)
		file.erase(dot);
	// (the path with the file's own name at its end, or without)
	if (!parts.empty() && (parts.back() == file || parts.back() == file + ".str"))
		parts.pop_back();
	if (pPath)
		free(pPath);
	if (pVariant)
		free(pVariant);
	// with the last folder, and without it: the language's
	for (int without = 0; without < 2; ++without)
	{
		if (without)
		{
			if (parts.empty())
				break;
			parts.pop_back();
		}
		for (size_t from = 0; from <= parts.size(); ++from)
		{
			std::string s;
			for (size_t i = from; i < parts.size(); ++i)
				s += parts[i] + '/';
			out.push_back(s + file);
		}
	}
	return out;
}

static const char* ResStringLocalized(const char* text, const std::vector<std::string>& sections)
{
	if (!g_pLocalization || text[0] != '$' || !text[1])
		return nullptr;
	for (const char* c = text + 1; *c; ++c)
		if (!(isalnum(static_cast<unsigned char>(*c)) || *c == '_' || *c == '.' || *c == '-'))
			return nullptr;
	const std::string key = LocKey(text + 1, strlen(text + 1));
	for (const auto& section : sections)
	{
		const auto it = g_pLocalization->find(section + '\n' + key);
		if (it != g_pLocalization->end())
			return it->second.c_str();
	}
	const auto it = g_pLocalization->find(key);
	return it == g_pLocalization->end() || it->second.empty() ? nullptr : it->second.c_str();
}

class cStringResIndexHash;

struct sStringTable
{
	cStringResIndexHash* LookupTable;
	char* pStringData;
};

class cStringResEntry
{
public:
	friend cStringResource;
	friend cStringResIndexHash;

	cStringResEntry(const char* pName, int nIndex)
		: m_pName{ nullptr }, m_nIndex{ nIndex }
	{
		if (!pName)
		{
			Warning(("cStringResEntry created with no name!\n"));
			return;
		}

		m_pName = static_cast<char*>(malloc(strlen(pName) + 1));
		strcpy(m_pName, pName);
	}

	~cStringResEntry()
	{
		if (m_pName)
		{
			free(m_pName);
			m_pName = nullptr;
		}
	}

private:
	char* m_pName;
	int m_nIndex;
};

class cStringResIndexHash : public cStrIHashSet<cStringResEntry*>
{
public:

	tHashSetKey GetKey(tHashSetNode p) const override
	{
		return p ? reinterpret_cast<tHashSetKey>(reinterpret_cast<cStringResEntry*>(p)->m_pName) : 0;
	}
};

cStringResource::cStringResource(IStore* pStore, const char* pName, IResType* pType)
	: cResourceBase{ pStore, pName, pType } {}

void* cStringResource::LoadData(ulong* pSize, ulong* pTimestamp, IResMemOverride* pResMem)
{
	cAutoResThreadLock lock{};
	cGrowingBlock pBlock{};

	if (!pResMem)
		return nullptr;

	auto* pStream = OpenStream();
	if (!pStream)
	{
		CriticalMsg1("Unable to open stream: %s", GetName());
		return nullptr;
	}

	LGALLOC_PUSH_CREDIT();
	auto* pTable = reinterpret_cast<sStringTable*>(pResMem->ResMalloc(sizeof(sStringTable)));
	LGALLOC_POP_CREDIT();

	pTable->LookupTable = new cStringResIndexHash{};

	static const bool s_tell = getenv("THIEF_TEST_SAY") != nullptr;   // (a test run's)
	const std::vector<std::string> sections = ResStringSections(this, GetName());
	auto finished = false;
	char name[64]{};
	while (!finished)
	{
		if (!GetStrName(pStream, name))
			break;

		if (!SkipWhitespace(pStream))
			break;

		auto ci = pStream->Getc();
		if (ci == -1)
			break;

		if (ci != '"')
		{
			Warning(("cStringRes: expected quote in %s, near char %ld\n", GetName(), pStream->GetPos())); // TODO ?
			if (!SkipLine(pStream))
				break;
			else
				continue;
		}

		auto c = ci;
		ci = pStream->Getc();
		if (ci == -1)
			break;
		c = ci;

		auto stringStart = pBlock.GetSize();
		while (c != '"')
		{
			if (c == '\\')
			{
				ci = pStream->Getc();
				if (ci == -1)
				{
					finished = true;
					break;
				}

				c = ci;

				switch (ci)
				{
				case '\n':
					break;
				case '\r':
					ci = pStream->Getc();
					if (ci == -1)
						finished = true;
					else
						c = ci;
					break;
				case 'n':
					pBlock.Append('\n');
					break;
				case 't':
					pBlock.Append('\t');
					break;
				default:
					pBlock.Append(static_cast<char>(c));
				}
			}
			else
			{
				pBlock.Append(static_cast<char>(c));
			}

			if (finished)
				break;

			ci = pStream->Getc();
			if (ci == -1)
			{
				finished = true;
				break;
			}
			c = ci;
		}

		if (finished)
			break;

		pBlock.Append('\0');
		// ("$Key": the localization's text instead)
		if (const char* localized = ResStringLocalized(static_cast<const char*>(pBlock.GetBlock()) + stringStart, sections))
		{
			const std::string text = localized;
			if (s_tell)
				fprintf(stderr, "String: %s %s -> \"%.60s\"\n", GetName(), name, localized);
			pBlock.SetSize(stringStart);
			for (char ch : text)
				pBlock.Append(ch);
			pBlock.Append('\0');
		}

		auto* pEntry = new cStringResEntry{ name, stringStart };
		pTable->LookupTable->Insert(pEntry);
	}

	auto finalSize = pBlock.GetSize();


	LGALLOC_PUSH_CREDIT();
	pTable->pStringData = static_cast<char*>(pResMem->ResMalloc(finalSize));
	LGALLOC_POP_CREDIT();

	memcpy(pTable->pStringData, pBlock.GetBlock(), finalSize);

	if (pTimestamp)
		*pTimestamp = pStream->LastModified();

	pStream->Close();
	pStream->Release();

	if (pSize)
		*pSize = finalSize;

	return pTable;
}

BOOL cStringResource::FreeData(void* pUntypedData, ulong nSize, IResMemOverride* pResMem)
{
	cAutoResThreadLock lock{};

	if (!pUntypedData)
		CriticalMsg("FreeData: nothing to free!");

	auto* pData = reinterpret_cast<sStringTable*>(pUntypedData);

	pResMem->ResFree(pData->pStringData);
	// if (pData->LookupTable) TODO ???

	pResMem->ResFree(pData);

	return TRUE;
}

void cStringResource::StringPreload(const char*)
{
	cAutoResThreadLock lock{};
	PreLoad();
}

char* cStringResource::StringLock(const char* pStrName)
{
	cAutoResThreadLock lock{};

	auto* pTable = reinterpret_cast<sStringTable*>(Lock());
	if (!pTable)
		return nullptr;

	auto* pEntry = pTable->LookupTable->Search(pStrName);
	if (pEntry)
		return &pTable->pStringData[pEntry->m_nIndex];

	Unlock();
	return nullptr;
}

void cStringResource::StringUnlock(const char* pStrName)
{
	cAutoResThreadLock lock{};

	Unlock();
}

BOOL cStringResource::StringExtract(const char* pStrName, char* pBuf, int nSize)
{
	cAutoResThreadLock lock{};

	
	auto* pStr = StringLock(pStrName);
	if (!pStr)
	{
		*pBuf = '\0';
		return FALSE;
	}

	strncpy(pBuf, pStr, nSize - 1);
	pBuf[nSize - 1] = '\0';

	StringUnlock(pStrName);

	return TRUE;
}

int cStringResource::SkipLine(IStoreStream* pStream)
{
	for (auto c = pStream->Getc(); c != '\n'; c = pStream->Getc())
		if (c == -1)
			return false;

	return true;
}

int cStringResource::SkipWhitespace(IStoreStream* pStream)
{
	while (true)
	{
		const auto c = pStream->Getc();
		if (c == -1)
			return false;

		if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
			continue;

		if (c != '/')
		{
			pStream->SetPos(pStream->GetPos() - 1);
			return true;
		}

		const auto next = pStream->Getc();
		if (next == -1)
			return false;

		if (next == '/')
		{
			if (!SkipLine(pStream))
				return false;
			continue;
		}

		if (next == '*')
		{
			int previous = 0;
			while (true)
			{
				const auto current = pStream->Getc();
				if (current == -1)
					return false;
				if (previous == '*' && current == '/')
					break;
				previous = current;
			}
			continue;
		}

		pStream->SetPos(pStream->GetPos() - 2);
		return true;
	}
}

int cStringResource::GetStrName(IStoreStream* pStream, char* pBuf)
{
	while (true)
	{
		auto idx = 0;
		if (!SkipWhitespace(pStream))
			return false;

		for (auto c = pStream->Getc(); isalnum(c) || c == '_'; c = pStream->Getc())
		{
			if (c == -1)
				return false;

			if (idx >= 64)
			{
				Warning(("cStringRes: name too long in %s, near char %ld\n", GetName(), pStream->GetPos()));
				if (!SkipLine(pStream))
					return false;
				continue;
			}
			
			pBuf[idx++] = static_cast<char>(c);
		}

		pStream->SetPos(pStream->GetPos() - 1);

		if (!idx)
		{
			Warning(("cStringRes: GetStrName: expected name in %s, near char %ld\n", GetName(), pStream->GetPos()));
			if (SkipLine(pStream))
				continue;
			return false;
		}

		pBuf[idx] = '\0';
		if (!SkipWhitespace(pStream))
			return false;

		auto c = pStream->Getc();
		if (c == -1)
			return false;

		if (c == ':')
			return true;
		else
		{
			Warning(("cStringRes: GetStrName: expected colon in %s, near char %ld\n", GetName(), pStream->GetPos()));
			if (SkipLine(pStream))
				continue;
			return false;
		}
	}
}
