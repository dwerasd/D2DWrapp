// D2DText.cpp
#include "D2DText.h"
#include "D2DDevice.h"

#include <algorithm>
#include <bit>
#include <cwchar>
#include <limits>


namespace d2d
{
	namespace
	{
		bool isHighSurrogate(wchar_t _ch)
		{
			return _ch >= 0xD800 && _ch <= 0xDBFF;
		}

		bool isLowSurrogate(wchar_t _ch)
		{
			return _ch >= 0xDC00 && _ch <= 0xDFFF;
		}

		// 64비트 FNV-1a. 고정 필드는 바이트 단위, 텍스트는 UTF-16 단위로 섞는다(키 전체를 따로 재검증).
		constexpr uint64_t kFnvPrime = 1099511628211ULL;
		constexpr uint64_t kFnvOffset = 14695981039346656037ULL;

		uint64_t fnvAppend(uint64_t _uHash, uint64_t _uValue, int _nBytes)
		{
			for (int i = 0; i < _nBytes; ++i)
			{
				_uHash ^= (_uValue >> (8 * i)) & 0xFFull;
				_uHash *= kFnvPrime;
			}
			return _uHash;
		}

		uint64_t fnvText(uint64_t _uHash, const wchar_t* _pText, size_t _nLen)
		{
			for (size_t i = 0; i < _nLen; ++i)
			{
				_uHash ^= static_cast<uint64_t>(_pText[i]);
				_uHash *= kFnvPrime;
			}
			return _uHash;
		}

		// 부동소수는 비트 비교(해시가 비트 기준이므로 -0/NaN 도 일치 판정을 같게 한다).
		uint32_t floatBits(float _fValue)
		{
			return std::bit_cast<uint32_t>(_fValue);
		}

		bool sameText(const std::wstring& _sText, const wchar_t* _pText, size_t _nLen)
		{
			return _sText.size() == _nLen && (_nLen == 0 || ::wmemcmp(_sText.data(), _pText, _nLen) == 0);
		}

		// 항목 수가 상한에 닿았을 때 호출. 최근 cap/2 조회 안에 쓰이지 않은 항목을 지우고, 하나도 못 지우면 전체 삭제.
		template <class MAP>
		void evictStale(MAP* _pMap, uint64_t _uTick, size_t _uCap)
		{
			const uint64_t uWindow = _uCap / 2;
			const size_t nBefore = _pMap->size();
			if (_uTick > uWindow)
			{
				const uint64_t uLimit = _uTick - uWindow;
				std::erase_if(*_pMap, [uLimit](const auto& _it) { return _it.second.uStamp < uLimit; });
			}
			if (_pMap->size() == nBefore) { _pMap->clear(); }
		}
	}

	D2D1_SIZE_F C_D2D_TEXT_LAYOUT::Measure() const
	{
		D2D1_SIZE_F size{ 0.0f, 0.0f };
		if (m_pLayout == nullptr) { return size; }
		DWRITE_TEXT_METRICS metrics{};
		if (SUCCEEDED(m_pLayout->GetMetrics(&metrics)))
		{
			size.width = metrics.widthIncludingTrailingWhitespace;
			size.height = metrics.height;
		}
		return size;
	}

	std::vector<DWRITE_LINE_METRICS> C_D2D_TEXT_LAYOUT::GetLineMetrics() const
	{
		std::vector<DWRITE_LINE_METRICS> lines;
		if (m_pLayout == nullptr) { return lines; }
		UINT32 count = 0;
		HRESULT hr = m_pLayout->GetLineMetrics(nullptr, 0, &count);
		if (hr != E_NOT_SUFFICIENT_BUFFER || count == 0) { return lines; }
		lines.resize(count);
		hr = m_pLayout->GetLineMetrics(lines.data(), count, &count);
		if (FAILED(hr)) { lines.clear(); }
		else
		{
			lines.resize(count);
			if (m_uVisibleLineCap > 0 && lines.size() > m_uVisibleLineCap)
			{
				lines.resize(m_uVisibleLineCap);
			}
		}
		return lines;
	}

	bool C_D2D_TEXT_LAYOUT::HitTestTextPosition(UINT32 _uPosition, bool _bTrailing,
		D2D1_POINT_2F* _pPoint, DWRITE_HIT_TEST_METRICS* _pMetrics) const
	{
		if (m_pLayout == nullptr || _pPoint == nullptr) { return false; }
		DWRITE_HIT_TEST_METRICS local{};
		float x = 0.0f;
		float y = 0.0f;
		const HRESULT hr = m_pLayout->HitTestTextPosition(_uPosition, _bTrailing, &x, &y,
			_pMetrics != nullptr ? _pMetrics : &local);
		if (FAILED(hr)) { return false; }
		*_pPoint = D2D1::Point2F(x, y);
		return true;
	}

	bool C_D2D_TEXT_LAYOUT::HitTestPoint(float _fX, float _fY, UINT32* _pPosition,
		bool* _pTrailing, bool* _pInside, DWRITE_HIT_TEST_METRICS* _pMetrics) const
	{
		if (m_pLayout == nullptr || _pPosition == nullptr || _pTrailing == nullptr) { return false; }
		BOOL trailing = FALSE;
		BOOL inside = FALSE;
		DWRITE_HIT_TEST_METRICS local{};
		DWRITE_HIT_TEST_METRICS* metrics = _pMetrics != nullptr ? _pMetrics : &local;
		const HRESULT hr = m_pLayout->HitTestPoint(_fX, _fY, &trailing, &inside, metrics);
		if (FAILED(hr)) { return false; }
		*_pPosition = metrics->textPosition;
		*_pTrailing = trailing != FALSE;
		if (_pInside != nullptr) { *_pInside = inside != FALSE; }
		return true;
	}

	void C_D2D_TEXT_LAYOUT::Draw(ID2D1RenderTarget* _pTarget, ID2D1Brush* _pBrush,
		D2D1_POINT_2F _origin) const
	{
		if (m_pLayout == nullptr || _pTarget == nullptr || _pBrush == nullptr) { return; }
		_pTarget->DrawTextLayout(_origin, m_pLayout.Get(), _pBrush,
			D2D1_DRAW_TEXT_OPTIONS_CLIP);
	}

	std::wstring C_D2D_TEXT_LAYOUT::SurrogateSafeSlice(std::wstring_view _text,
		UINT32 _uStart, UINT32 _uLength)
	{
		std::size_t start = (std::min<std::size_t>)(_uStart, _text.size());
		std::size_t end = (std::min<std::size_t>)(start + static_cast<std::size_t>(_uLength), _text.size());
		if (start > 0 && start < _text.size() && isLowSurrogate(_text[start]) &&
			isHighSurrogate(_text[start - 1]))
		{
			--start;
		}
		if (end > 0 && end < _text.size() && isHighSurrogate(_text[end - 1]) &&
			isLowSurrogate(_text[end]))
		{
			++end;
		}
		return std::wstring(_text.substr(start, end - start));
	}

	C_D2D_TEXT::C_D2D_TEXT()
		: m_pOwner(nullptr)
		, m_uDrawTick(0)
		, m_uMeasureTick(0)
	{
	}

	C_D2D_TEXT::~C_D2D_TEXT()
	{
		Shutdown();
	}

	bool C_D2D_TEXT::Initialize(C_D2D_DEVICE* _pOwner)
	{
		if (_pOwner == nullptr) { return false; }
		m_pOwner = _pOwner;
		return true;
	}

	void C_D2D_TEXT::Shutdown()
	{
		// 레이아웃이 포맷을 참조하므로 포맷보다 먼저 비운다.
		m_mapDrawLayouts.clear();
		m_mapMeasures.clear();
		m_mapFormats.clear();
		m_pOwner = nullptr;
	}

	IDWriteTextFormat* C_D2D_TEXT::GetFormat(LPCWSTR _pFont, float _fSize, DWRITE_FONT_WEIGHT _weight)
	{
		if (m_pOwner == nullptr || _pFont == nullptr) { return nullptr; }

		// 캐시 키 = "폰트|크기|굵기"
		std::wstring sKey(_pFont);
		sKey += L'|';
		sKey += std::to_wstring(static_cast<int>(_fSize * 100.0f));
		sKey += L'|';
		sKey += std::to_wstring(static_cast<int>(_weight));

		const auto it = m_mapFormats.find(sKey);
		if (it != m_mapFormats.end()) { return it->second.Get(); }

		IDWriteFactory* pDW = m_pOwner->GetDWrite();
		if (pDW == nullptr) { return nullptr; }

		Microsoft::WRL::ComPtr<IDWriteTextFormat> pFormat;
		const HRESULT hr = pDW->CreateTextFormat(_pFont, nullptr,
			_weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
			_fSize, L"ko-kr", pFormat.GetAddressOf());
		if (FAILED(hr)) { return nullptr; }

		IDWriteTextFormat* pRet = pFormat.Get();
		m_mapFormats.emplace(std::move(sKey), std::move(pFormat));
		return pRet;
	}

	C_D2D_TEXT_LAYOUT C_D2D_TEXT::CreateLayout(LPCWSTR _pText, IDWriteTextFormat* _pFormat,
		float _fMaxWidth, float _fMaxHeight, UINT32 _uMaxLines)
	{
		C_D2D_TEXT_LAYOUT result;
		if (m_pOwner == nullptr || _pText == nullptr || _pFormat == nullptr) { return result; }
		IDWriteFactory* pDW = m_pOwner->GetDWrite();
		if (pDW == nullptr) { return result; }

		result.m_sText = _pText;
		const float maxWidth = (_fMaxWidth > 0.0f) ? _fMaxWidth : 100000.0f;
		const float maxHeight = (_fMaxHeight > 0.0f) ? _fMaxHeight : 100000.0f;
		HRESULT hr = pDW->CreateTextLayout(result.m_sText.data(),
			static_cast<UINT32>(result.m_sText.size()), _pFormat, maxWidth, maxHeight,
			result.m_pLayout.GetAddressOf());
		if (FAILED(hr)) { return C_D2D_TEXT_LAYOUT{}; }
		result.m_pLayout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

		if (_uMaxLines > 0)
		{
			const std::vector<DWRITE_LINE_METRICS> lines = result.GetLineMetrics();
			if (lines.size() > _uMaxLines)
			{
				float visibleHeight = 0.0f;
				for (UINT32 i = 0; i < _uMaxLines; ++i) { visibleHeight += lines[i].height; }
				hr = result.m_pLayout->SetMaxHeight((std::min)(maxHeight, visibleHeight));
				if (SUCCEEDED(hr))
				{
					DWRITE_TRIMMING trimming{};
					trimming.granularity = DWRITE_TRIMMING_GRANULARITY_WORD;
					hr = pDW->CreateEllipsisTrimmingSign(_pFormat,
						result.m_pTrimmingSign.GetAddressOf());
					if (SUCCEEDED(hr))
					{
						hr = result.m_pLayout->SetTrimming(&trimming, result.m_pTrimmingSign.Get());
						if (SUCCEEDED(hr)) { result.m_uVisibleLineCap = _uMaxLines; }
					}
				}
			}
		}
		return result;
	}

	//------------------------------------------------------------------------------------------------
	// IDWriteTextLayout 으로 실제 픽셀 크기 측정. 라벨 배치/히트테스트용.
	//------------------------------------------------------------------------------------------------
	D2D1_SIZE_F C_D2D_TEXT::Measure(LPCWSTR _pText, IDWriteTextFormat* _pFormat, float _fMaxWidth)
	{
		D2D1_SIZE_F size{ 0.0f, 0.0f };
		if (m_pOwner == nullptr || _pText == nullptr || _pFormat == nullptr) { return size; }

		// 키 폭은 CreateLayout 과 같은 정규화(<=0 -> 100000). 조회는 할당 없음(해시 -> 키 재검증).
		const float fMaxW = (_fMaxWidth > 0.0f) ? _fMaxWidth : 100000.0f;
		const size_t nLen = ::wcslen(_pText);
		uint64_t uHash = fnvAppend(kFnvOffset, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(_pFormat)), 8);
		uHash = fnvAppend(uHash, floatBits(fMaxW), 4);
		uHash = fnvText(uHash, _pText, nLen);
		const uint64_t uTick = ++m_uMeasureTick;

		const auto it = m_mapMeasures.find(uHash);
		if (it != m_mapMeasures.end())
		{
			_MEASURE_ENTRY& e = it->second;
			if (e.pFmt == _pFormat && floatBits(e.fMaxW) == floatBits(fMaxW) && sameText(e.sText, _pText, nLen))
			{
				e.uStamp = uTick;
				return e.size;
			}
		}

		// 미스 - 기존 경로 그대로 계산(캐시 값이 비트 단위로 같다). 생성 실패는 캐시하지 않는다.
		const C_D2D_TEXT_LAYOUT layout = CreateLayout(_pText, _pFormat, _fMaxWidth);
		size = layout.Measure();
		if (!layout.IsValid()) { return size; }

		if (it != m_mapMeasures.end())
		{
			// 해시 일치 + 키 불일치 - 그 자리를 덮어쓴다.
			_MEASURE_ENTRY& e = it->second;
			e.pFmt = _pFormat;
			e.fMaxW = fMaxW;
			e.sText.assign(_pText, nLen);
			e.size = size;
			e.uStamp = uTick;
			return size;
		}
		if (m_mapMeasures.size() >= kCacheCap) { evictStale(&m_mapMeasures, uTick, kCacheCap); }
		_MEASURE_ENTRY e;
		e.pFmt = _pFormat;
		e.fMaxW = fMaxW;
		e.sText.assign(_pText, nLen);
		e.size = size;
		e.uStamp = uTick;
		m_mapMeasures.emplace(uHash, std::move(e));
		return size;
	}

	//------------------------------------------------------------------------------------------------
	// 그리기용 레이아웃 캐시. 같은 (포맷, 최대 폭/높이, 텍스트)면 DirectWrite 레이아웃을 재사용한다.
	//------------------------------------------------------------------------------------------------
	Microsoft::WRL::ComPtr<IDWriteTextLayout> C_D2D_TEXT::GetDrawLayout(IDWriteTextFormat* _pFormat,
		const wchar_t* _pText, UINT32 _uLen, float _fMaxWidth, float _fMaxHeight)
	{
		Microsoft::WRL::ComPtr<IDWriteTextLayout> pRet;
		if (m_pOwner == nullptr || _pText == nullptr || _pFormat == nullptr) { return pRet; }

		uint64_t uHash = fnvAppend(kFnvOffset, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(_pFormat)), 8);
		uHash = fnvAppend(uHash, floatBits(_fMaxWidth), 4);
		uHash = fnvAppend(uHash, floatBits(_fMaxHeight), 4);
		uHash = fnvText(uHash, _pText, _uLen);
		const uint64_t uTick = ++m_uDrawTick;

		const auto it = m_mapDrawLayouts.find(uHash);
		if (it != m_mapDrawLayouts.end())
		{
			_DRAW_ENTRY& e = it->second;
			if (e.pFmt == _pFormat && floatBits(e.fMaxW) == floatBits(_fMaxWidth)
				&& floatBits(e.fMaxH) == floatBits(_fMaxHeight) && sameText(e.sText, _pText, _uLen))
			{
				e.uStamp = uTick;
				return e.pLayout;
			}
		}

		IDWriteFactory* pDW = m_pOwner->GetDWrite();
		if (pDW == nullptr) { return pRet; }
		Microsoft::WRL::ComPtr<IDWriteTextLayout> pNew;
		if (FAILED(pDW->CreateTextLayout(_pText, _uLen, _pFormat, _fMaxWidth, _fMaxHeight, pNew.GetAddressOf())))
		{
			return pRet;
		}

		if (it != m_mapDrawLayouts.end())
		{
			// 해시 일치 + 키 불일치 - 그 자리를 덮어쓴다.
			_DRAW_ENTRY& e = it->second;
			e.pFmt = _pFormat;
			e.fMaxW = _fMaxWidth;
			e.fMaxH = _fMaxHeight;
			e.sText.assign(_pText, _uLen);
			e.pLayout = pNew;
			e.uStamp = uTick;
			return pNew;
		}
		if (m_mapDrawLayouts.size() >= kCacheCap) { evictStale(&m_mapDrawLayouts, uTick, kCacheCap); }
		_DRAW_ENTRY e;
		e.pFmt = _pFormat;
		e.fMaxW = _fMaxWidth;
		e.fMaxH = _fMaxHeight;
		e.sText.assign(_pText, _uLen);
		e.pLayout = pNew;
		e.uStamp = uTick;
		m_mapDrawLayouts.emplace(uHash, std::move(e));
		return pNew;
	}
}
