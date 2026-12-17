// D2DGuiContext.cpp
#include "D2DGuiContext.h"
#include "D2DDevice.h"
#include "D2DSwapTarget.h"
#include "D2DBrushCache.h"
#include "D2DText.h"

#include <cwchar>
#include <cstring>
#include <utility>


namespace d2d
{
	namespace
	{
		// 기록 한 건(op 1바이트 + 인자 원시 바이트)을 스택에서 조립해 한 번에 붙인다. 최대 op = FillQuad(1+32+4).
		struct _REC_BUF
		{
			uint8_t b[64];
			size_t  n;

			_REC_BUF() : n(0) {}
			template<typename T> void Put(const T& _tValue) { std::memcpy(b + n, &_tValue, sizeof(T)); n += sizeof(T); }
		};

		struct _REC_READER
		{
			const uint8_t* p;

			template<typename T> T Get() { T v; std::memcpy(&v, p, sizeof(T)); p += sizeof(T); return v; }
		};

		constexpr size_t   kRecHeaderBytes = sizeof(uint32_t) * 2 + sizeof(float);	// 픽셀 W, 픽셀 H, DPI
		constexpr uint32_t kRecNullText    = 0xFFFFFFFFu;							// DrawText 의 _pText == nullptr 표지
	}

	C_DRAW_CONTEXT_D2D::C_DRAW_CONTEXT_D2D()
		: m_pDevice(nullptr)
		, m_pDC(nullptr)
		, m_pBrush(nullptr)
		, m_pText(nullptr)
	{
		m_bRecording = false;
		m_bForceNext = false;
		m_nRecCommitMs = 0;
		m_pRecDevice = nullptr;
		for (int i = 0; i < 3; ++i) { m_bDown[i] = false; m_bPrevDown[i] = false; }
		for (int i = 0; i < 256; ++i) { m_bKey[i] = false; m_bKeyHeld[i] = false; }
		m_fWheel = 0.0f;
		m_bCapture = false;
		m_nFrame = 0;
		m_nLastLDownFrame = -1000;
		m_LastLDownPos = dxgui::_DXG_POINT(0.0f, 0.0f);
		m_bDblClick = false;
	}

	void C_DRAW_CONTEXT_D2D::Bind(C_D2D_DEVICE* _pDevice, C_D2D_SWAP_TARGET* _pTarget,
		C_D2D_BRUSH_CACHE* _pBrush, C_D2D_TEXT* _pText)
	{
		m_pDevice = _pDevice;
		m_pDC     = (_pTarget != nullptr) ? _pTarget->GetDC() : nullptr;
		m_pBrush  = _pBrush;
		m_pText   = _pText;
	}

	void C_DRAW_CONTEXT_D2D::Bind(C_D2D_DEVICE* _pDevice, ID2D1DeviceContext* _pDC,
		C_D2D_BRUSH_CACHE* _pBrush, C_D2D_TEXT* _pText)
	{
		m_pDevice = _pDevice;
		m_pDC     = _pDC;
		m_pBrush  = _pBrush;
		m_pText   = _pText;
	}

	void C_DRAW_CONTEXT_D2D::Clear(uint32_t _argb)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_CLEAR));
			r_.Put(_argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->clear_(_argb);
	}

	void C_DRAW_CONTEXT_D2D::clear_(uint32_t _argb)
	{
		if (m_pDC != nullptr) { m_pDC->Clear(ToColorF(_argb)); }
	}

	//------------------------------------------------------------------------------------------------
	// 프레임 기록 - 출력 op 인자를 바이트 그대로 쌓아 직전 표시 프레임과 비교한다(바이트 비교라 -0.0/0.0 같은
	// 동치 값은 "변함"으로 판정하지만 그건 다시 그릴 뿐이라 안전하다).
	//------------------------------------------------------------------------------------------------
	void C_DRAW_CONTEXT_D2D::recBytes_(const void* _pBytes, size_t _nBytes)
	{
		const uint8_t* const pB = static_cast<const uint8_t*>(_pBytes);
		m_vRecCur.insert(m_vRecCur.end(), pB, pB + _nBytes);
	}

	void C_DRAW_CONTEXT_D2D::BeginRecord(uint32_t _uPxW, uint32_t _uPxH, float _fDpi)
	{
		m_vRecCur.clear();	// 용량은 유지(프레임마다 재할당 없음)
		_REC_BUF r_;
		r_.Put(_uPxW);
		r_.Put(_uPxH);
		r_.Put(_fDpi);
		this->recBytes_(r_.b, r_.n);
		m_bRecording = true;
	}

	bool C_DRAW_CONTEXT_D2D::EndRecord()
	{
		m_bRecording = false;
		if (m_bForceNext || m_vRecPrev.empty()) { return true; }
		// 다른 창이 공유 디바이스를 재생성했다면(디바이스 로스) 이 창의 스왑체인도 새로 그려야 복구된다.
		const ID3D11Device* const pDev = (m_pDevice != nullptr) ? m_pDevice->GetD3DDevice() : nullptr;
		if (pDev != m_pRecDevice) { return true; }
		// 디바이스가 제거됐으면(드라이버 재시작·어댑터 교체) 그려서 EndDraw 실패 -> 기존 복구 경로를 탄다.
		if (pDev != nullptr && m_pDevice->GetD3DDevice()->GetDeviceRemovedReason() != S_OK) { return true; }
		if (::GetTickCount64() - m_nRecCommitMs >= kRecMaxSkipMs) { return true; }
		if (m_vRecCur.size() != m_vRecPrev.size()) { return true; }
		return std::memcmp(m_vRecCur.data(), m_vRecPrev.data(), m_vRecCur.size()) != 0;
	}

	void C_DRAW_CONTEXT_D2D::CommitRecord()
	{
		std::swap(m_vRecCur, m_vRecPrev);
		m_pRecDevice = (m_pDevice != nullptr) ? m_pDevice->GetD3DDevice() : nullptr;
		m_bForceNext = false;
		m_nRecCommitMs = ::GetTickCount64();
	}

	void C_DRAW_CONTEXT_D2D::Replay()
	{
		this->replayBuf_(m_vRecCur);
	}

	bool C_DRAW_CONTEXT_D2D::ShownHeader(uint32_t* _pW, uint32_t* _pH, float* _pDpi, long long* _pAgeMs) const
	{
		if (m_vRecPrev.size() < kRecHeaderBytes) { return false; }
		_REC_READER rd_{ m_vRecPrev.data() };
		const uint32_t uW = rd_.Get<uint32_t>();
		const uint32_t uH = rd_.Get<uint32_t>();
		const float fDpi = rd_.Get<float>();
		if (_pW != nullptr) { *_pW = uW; }
		if (_pH != nullptr) { *_pH = uH; }
		if (_pDpi != nullptr) { *_pDpi = fDpi; }
		if (_pAgeMs != nullptr) { *_pAgeMs = static_cast<long long>(::GetTickCount64() - m_nRecCommitMs); }
		return true;
	}

	HRESULT C_DRAW_CONTEXT_D2D::CaptureShownToCpu(ID2D1DeviceContext* _pDC, const D2D1_RECT_U* _pCropPx, ID2D1Bitmap1** _ppOut)
	{
		if (_pDC == nullptr || _ppOut == nullptr) { return E_POINTER; }
		*_ppOut = nullptr;
		if (m_bRecording) { return E_ILLEGAL_METHOD_CALL; }	// 기록 중(렌더 안)에는 부르지 않는다
		uint32_t uW = 0;
		uint32_t uH = 0;
		float fDpi = 96.0f;
		if (!this->ShownHeader(&uW, &uH, &fDpi, nullptr) || uW <= 1 || uH <= 1) { return S_FALSE; }
		if (!(fDpi > 0.0f)) { fDpi = 96.0f; }

		// 자르기 사각형 - 기록 크기로 자른다. 비면 S_FALSE
		D2D1_RECT_U rcSrc_ = D2D1::RectU(0, 0, uW, uH);
		if (_pCropPx != nullptr)
		{
			rcSrc_.left   = (_pCropPx->left < uW) ? _pCropPx->left : uW;
			rcSrc_.top    = (_pCropPx->top < uH) ? _pCropPx->top : uH;
			rcSrc_.right  = (_pCropPx->right < uW) ? _pCropPx->right : uW;
			rcSrc_.bottom = (_pCropPx->bottom < uH) ? _pCropPx->bottom : uH;
			if (rcSrc_.right <= rcSrc_.left || rcSrc_.bottom <= rcSrc_.top) { return S_FALSE; }
		}

		const D2D1_PIXEL_FORMAT pf_ = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
		Microsoft::WRL::ComPtr<ID2D1Bitmap1> pOff_;
		const D2D1_BITMAP_PROPERTIES1 bpOff_ = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf_, fDpi, fDpi);
		HRESULT hr = _pDC->CreateBitmap(D2D1::SizeU(uW, uH), nullptr, 0, &bpOff_, &pOff_);
		if (FAILED(hr)) { return hr; }

		// 대상·DPI·바인드 DC 를 잠시 바꿔 직전 표시 기록을 다시 그린다 - 끝나면 전부 되돌린다
		Microsoft::WRL::ComPtr<ID2D1Image> pOldTarget_;
		_pDC->GetTarget(&pOldTarget_);
		float fOldDpiX = 96.0f;
		float fOldDpiY = 96.0f;
		_pDC->GetDpi(&fOldDpiX, &fOldDpiY);
		ID2D1DeviceContext* const pOldBound_ = m_pDC;
		m_pDC = _pDC;
		_pDC->SetTarget(pOff_.Get());
		_pDC->SetDpi(fDpi, fDpi);
		_pDC->BeginDraw();
		this->replayBuf_(m_vRecPrev);
		hr = _pDC->EndDraw();
		_pDC->SetTarget(pOldTarget_.Get());
		_pDC->SetDpi(fOldDpiX, fOldDpiY);
		m_pDC = pOldBound_;
		if (FAILED(hr)) { return hr; }

		Microsoft::WRL::ComPtr<ID2D1Bitmap1> pCpu_;
		const D2D1_BITMAP_PROPERTIES1 bpCpu_ = D2D1::BitmapProperties1(
			D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf_, fDpi, fDpi);
		hr = _pDC->CreateBitmap(D2D1::SizeU(rcSrc_.right - rcSrc_.left, rcSrc_.bottom - rcSrc_.top), nullptr, 0, &bpCpu_, &pCpu_);
		if (FAILED(hr)) { return hr; }
		const D2D1_POINT_2U ptDst_ = D2D1::Point2U(0, 0);
		hr = pCpu_->CopyFromBitmap(&ptDst_, pOff_.Get(), &rcSrc_);
		if (FAILED(hr)) { return hr; }
		*_ppOut = pCpu_.Detach();
		return S_OK;
	}

	void C_DRAW_CONTEXT_D2D::replayBuf_(const std::vector<uint8_t>& _vRec)
	{
		if (_vRec.size() < kRecHeaderBytes) { return; }
		const uint8_t* const pEnd = _vRec.data() + _vRec.size();
		_REC_READER rd_{ _vRec.data() + kRecHeaderBytes };
		while (rd_.p < pEnd)
		{
			switch (rd_.Get<uint8_t>())
			{
			case REC_CLEAR:
				this->clear_(rd_.Get<uint32_t>());
				break;
			case REC_TEXT:
			{
				const dxgui::FontHandle hFont = rd_.Get<dxgui::FontHandle>();
				const float fScale = rd_.Get<float>();
				const dxgui::_DXG_POINT pos = rd_.Get<dxgui::_DXG_POINT>();
				const dxgui::_DXG_COLOR color(rd_.Get<uint32_t>());
				const uint32_t uLen = rd_.Get<uint32_t>();
				if (uLen == kRecNullText)
				{
					this->drawText_(hFont, pos, nullptr, color, fScale);
					break;
				}
				// 기록 안의 UTF-16 은 정렬 보장이 없고 NUL 종단도 없으므로 스크래치로 복원해 넘긴다.
				m_vRecText.resize(static_cast<size_t>(uLen) + 1);
				std::memcpy(m_vRecText.data(), rd_.p, static_cast<size_t>(uLen) * sizeof(wchar_t));
				m_vRecText[uLen] = L'\0';
				rd_.p += static_cast<size_t>(uLen) * sizeof(wchar_t);
				this->drawText_(hFont, pos, m_vRecText.data(), color, fScale);
				break;
			}
			case REC_FILL_RECT:
			{
				const dxgui::_DXG_RECT rect = rd_.Get<dxgui::_DXG_RECT>();
				this->fillRect_(rect, dxgui::_DXG_COLOR(rd_.Get<uint32_t>()));
				break;
			}
			case REC_RECT_OUTLINE:
			{
				const dxgui::_DXG_RECT rect = rd_.Get<dxgui::_DXG_RECT>();
				const dxgui::_DXG_COLOR color(rd_.Get<uint32_t>());
				this->drawRectOutline_(rect, color, rd_.Get<float>());
				break;
			}
			case REC_LINE:
			{
				const dxgui::_DXG_POINT a = rd_.Get<dxgui::_DXG_POINT>();
				const dxgui::_DXG_POINT b = rd_.Get<dxgui::_DXG_POINT>();
				const dxgui::_DXG_COLOR color(rd_.Get<uint32_t>());
				this->drawLine_(a, b, color, rd_.Get<float>());
				break;
			}
			case REC_FILL_ROUND_RECT:
			{
				const dxgui::_DXG_RECT rect = rd_.Get<dxgui::_DXG_RECT>();
				const float fRadius = rd_.Get<float>();
				this->fillRoundRect_(rect, fRadius, dxgui::_DXG_COLOR(rd_.Get<uint32_t>()));
				break;
			}
			case REC_ROUND_RECT_OUTLINE:
			{
				const dxgui::_DXG_RECT rect = rd_.Get<dxgui::_DXG_RECT>();
				const float fRadius = rd_.Get<float>();
				const dxgui::_DXG_COLOR color(rd_.Get<uint32_t>());
				this->drawRoundRectOutline_(rect, fRadius, color, rd_.Get<float>());
				break;
			}
			case REC_PUSH_CLIP:
				this->pushClipRect_(rd_.Get<dxgui::_DXG_RECT>());
				break;
			case REC_POP_CLIP:
				this->popClipRect_();
				break;
			case REC_FILL_QUAD:
			{
				dxgui::_DXG_POINT pts[4];
				for (int i = 0; i < 4; ++i) { pts[i] = rd_.Get<dxgui::_DXG_POINT>(); }
				this->fillQuad_(pts, dxgui::_DXG_COLOR(rd_.Get<uint32_t>()));
				break;
			}
			case REC_FILL_TRIANGLE:
			{
				dxgui::_DXG_POINT pts[3];
				for (int i = 0; i < 3; ++i) { pts[i] = rd_.Get<dxgui::_DXG_POINT>(); }
				this->fillTriangle_(pts, dxgui::_DXG_COLOR(rd_.Get<uint32_t>()));
				break;
			}
			case REC_FILL_CIRCLE:
			{
				const dxgui::_DXG_POINT c = rd_.Get<dxgui::_DXG_POINT>();
				const float fRadius = rd_.Get<float>();
				this->fillCircle_(c, fRadius, dxgui::_DXG_COLOR(rd_.Get<uint32_t>()));
				break;
			}
			case REC_DRAW_CIRCLE:
			{
				const dxgui::_DXG_POINT c = rd_.Get<dxgui::_DXG_POINT>();
				const float fRadius = rd_.Get<float>();
				const dxgui::_DXG_COLOR color(rd_.Get<uint32_t>());
				this->drawCircle_(c, fRadius, color, rd_.Get<float>());
				break;
			}
			default:
				return;	// 알 수 없는 op - 기록이 손상됐다. 더 해석하지 않는다.
			}
		}
	}

	//------------------------------------------------------------------------------------------------
	// 입력 주입 / 프레임 경계
	//------------------------------------------------------------------------------------------------
	void C_DRAW_CONTEXT_D2D::SetMouseButton(dxgui::E_DXG_MOUSE_BUTTON _btn, bool _bDown)
	{
		const int i = static_cast<int>(_btn);
		if (i < 0 || i >= 3) { return; }
		// 좌클릭 down - 더블클릭 판정(직전 down 과 시간/거리 근접).
		if (i == 0 && _bDown)
		{
			const float dx = m_Mouse.x - m_LastLDownPos.x;
			const float dy = m_Mouse.y - m_LastLDownPos.y;
			m_bDblClick = (m_nFrame - m_nLastLDownFrame <= 30) && (dx * dx + dy * dy < 36.0f);
			m_nLastLDownFrame = m_nFrame;
			m_LastLDownPos = m_Mouse;
		}
		m_bDown[i] = _bDown;
	}

	void C_DRAW_CONTEXT_D2D::SetKey(int _nVK, bool _bDown)
	{
		if (_nVK >= 0 && _nVK < 256)
		{
			if (_bDown) { m_bKey[_nVK] = true; }	// 에지(NewFrame 클리어)
			m_bKeyHeld[_nVK] = _bDown;				// 레벨(KEYUP 까지 유지)
		}
	}

	// 클립보드 - CF_UNICODETEXT. 호스트 OS 서비스(렌더와 무관). 윈도우 핸들 불필요(NULL 소유).
	void C_DRAW_CONTEXT_D2D::SetClipboardText(const wchar_t* _pText)
	{
		if (_pText == nullptr || !::OpenClipboard(nullptr)) { return; }
		::EmptyClipboard();
		const size_t nLen = ::wcslen(_pText);
		const HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, (nLen + 1) * sizeof(wchar_t));
		if (hMem != nullptr)
		{
			void* p = ::GlobalLock(hMem);
			if (p != nullptr)
			{
				::memcpy(p, _pText, (nLen + 1) * sizeof(wchar_t));
				::GlobalUnlock(hMem);
				::SetClipboardData(CF_UNICODETEXT, hMem);	// 성공 시 소유권 OS 이전
			}
			else { ::GlobalFree(hMem); }
		}
		::CloseClipboard();
	}

	const wchar_t* C_DRAW_CONTEXT_D2D::GetClipboardText()
	{
		m_sClipboard.clear();
		if (!::IsClipboardFormatAvailable(CF_UNICODETEXT) || !::OpenClipboard(nullptr)) { return nullptr; }
		const HANDLE hData = ::GetClipboardData(CF_UNICODETEXT);
		if (hData != nullptr)
		{
			const wchar_t* p = static_cast<const wchar_t*>(::GlobalLock(hData));
			if (p != nullptr) { m_sClipboard = p; ::GlobalUnlock(hData); }
		}
		::CloseClipboard();
		return m_sClipboard.empty() ? nullptr : m_sClipboard.c_str();
	}

	void C_DRAW_CONTEXT_D2D::PushTextInput(const wchar_t* _pText)
	{
		if (_pText != nullptr) { m_sTextInput += _pText; }
	}

	void C_DRAW_CONTEXT_D2D::NewFrame()
	{
		for (int i = 0; i < 3; ++i) { m_bPrevDown[i] = m_bDown[i]; }
		for (int i = 0; i < 256; ++i) { m_bKey[i] = false; }
		m_sTextInput.clear();
		m_fWheel = 0.0f;
		++m_nFrame;
		m_bDblClick = false;
	}

	//------------------------------------------------------------------------------------------------
	// 내부 헬퍼
	//------------------------------------------------------------------------------------------------
	ID2D1SolidColorBrush* C_DRAW_CONTEXT_D2D::brush_(uint32_t _argb)
	{
		return (m_pBrush != nullptr) ? m_pBrush->GetBrush(_argb) : nullptr;
	}

	IDWriteTextFormat* C_DRAW_CONTEXT_D2D::fmt_(dxgui::FontHandle _h, float _fScale)
	{
		if (m_pText == nullptr || _h < 0
			|| _h >= static_cast<dxgui::FontHandle>(m_vFonts.size()))
		{
			return nullptr;
		}
		const _FONT_ENT& e = m_vFonts[static_cast<size_t>(_h)];
		const float fSize = e.fSize * (_fScale > 0.0f ? _fScale : 1.0f);
		return m_pText->GetFormat(e.sFace.c_str(), fSize, e.weight);
	}

	void C_DRAW_CONTEXT_D2D::fillPolygon_(const D2D1_POINT_2F* _pPts, UINT _uCount, uint32_t _argb)
	{
		ID2D1SolidColorBrush* pB = brush_(_argb);
		if (m_pDC == nullptr || m_pDevice == nullptr || pB == nullptr
			|| _pPts == nullptr || _uCount < 3)
		{
			return;
		}
		ID2D1Factory1* pFactory = m_pDevice->GetFactory();
		if (pFactory == nullptr) { return; }

		Microsoft::WRL::ComPtr<ID2D1PathGeometry> pGeo;
		if (FAILED(pFactory->CreatePathGeometry(pGeo.GetAddressOf()))) { return; }
		Microsoft::WRL::ComPtr<ID2D1GeometrySink> pSink;
		if (FAILED(pGeo->Open(pSink.GetAddressOf()))) { return; }
		pSink->BeginFigure(_pPts[0], D2D1_FIGURE_BEGIN_FILLED);
		pSink->AddLines(_pPts + 1, _uCount - 1);
		pSink->EndFigure(D2D1_FIGURE_END_CLOSED);
		pSink->Close();
		m_pDC->FillGeometry(pGeo.Get(), pB);
	}

	//------------------------------------------------------------------------------------------------
	// 폰트 / 텍스트
	//------------------------------------------------------------------------------------------------
	dxgui::FontHandle C_DRAW_CONTEXT_D2D::RegisterFont(const wchar_t* _pFace, uint32_t _uPxHeight, bool _bBold)
	{
		_FONT_ENT e;
		e.sFace  = (_pFace != nullptr) ? _pFace : L"맑은 고딕";
		e.fSize  = static_cast<float>(_uPxHeight);
		e.weight = _bBold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
		m_vFonts.push_back(std::move(e));
		return static_cast<dxgui::FontHandle>(m_vFonts.size() - 1);
	}

	dxgui::_DXG_SIZE C_DRAW_CONTEXT_D2D::MeasureText(dxgui::FontHandle _hFont, const wchar_t* _pText, float _fScale)
	{
		IDWriteTextFormat* pFmt = fmt_(_hFont, _fScale);
		if (pFmt == nullptr || _pText == nullptr) { return dxgui::_DXG_SIZE(0.0f, 0.0f); }
		const D2D1_SIZE_F sz = m_pText->Measure(_pText, pFmt);
		return dxgui::_DXG_SIZE(sz.width, sz.height);
	}

	float C_DRAW_CONTEXT_D2D::GetFontHeight(dxgui::FontHandle _hFont, float _fScale)
	{
		IDWriteTextFormat* pFmt = fmt_(_hFont, _fScale);
		if (pFmt == nullptr) { return 0.0f; }
		// 한 줄 높이 - 대표 글리프 측정(상/하 디센더 포함).
		const D2D1_SIZE_F sz = m_pText->Measure(L"Ag", pFmt);
		return sz.height;
	}

	void C_DRAW_CONTEXT_D2D::DrawText(dxgui::FontHandle _hFont, dxgui::_DXG_POINT _pos,
		const wchar_t* _pText, dxgui::_DXG_COLOR _color, float _fScale)
	{
		if (m_bRecording)
		{
			// 문자열은 호출자의 임시 버퍼일 수 있으므로 포인터가 아니라 내용을 기록한다.
			const uint32_t uLen = (_pText != nullptr) ? static_cast<uint32_t>(::wcslen(_pText)) : kRecNullText;
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_TEXT));
			r_.Put(_hFont);
			r_.Put(_fScale);
			r_.Put(_pos);
			r_.Put(_color.argb);
			r_.Put(uLen);
			this->recBytes_(r_.b, r_.n);
			if (_pText != nullptr) { this->recBytes_(_pText, static_cast<size_t>(uLen) * sizeof(wchar_t)); }
			return;
		}
		this->drawText_(_hFont, _pos, _pText, _color, _fScale);
	}

	void C_DRAW_CONTEXT_D2D::drawText_(dxgui::FontHandle _hFont, dxgui::_DXG_POINT _pos,
		const wchar_t* _pText, dxgui::_DXG_COLOR _color, float _fScale)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		IDWriteTextFormat* pFmt = fmt_(_hFont, _fScale);
		if (m_pDC == nullptr || pB == nullptr || pFmt == nullptr || _pText == nullptr) { return; }
		// 좌상단(_pos) 기준 - 넉넉한 레이아웃 박스, 정렬은 포맷 기본(leading/near).
		// 같은 문자열은 캐시한 레이아웃을 재사용한다(D2D DrawText 는 호출마다 레이아웃을 새로 만든다).
		const UINT32 uLen = static_cast<UINT32>(::wcslen(_pText));
		const Microsoft::WRL::ComPtr<IDWriteTextLayout> pLayout =
			m_pText->GetDrawLayout(pFmt, _pText, uLen, 100000.0f, 100000.0f);
		if (pLayout != nullptr)
		{
			m_pDC->DrawTextLayout(D2D1::Point2F(_pos.x, _pos.y), pLayout.Get(), pB, D2D1_DRAW_TEXT_OPTIONS_NONE);
			return;
		}
		const D2D1_RECT_F rc = D2D1::RectF(_pos.x, _pos.y, _pos.x + 100000.0f, _pos.y + 100000.0f);
		m_pDC->DrawText(_pText, uLen, pFmt, &rc, pB,
			D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
	}

	//------------------------------------------------------------------------------------------------
	// 도형
	//------------------------------------------------------------------------------------------------
	void C_DRAW_CONTEXT_D2D::FillRect(dxgui::_DXG_RECT _rect, dxgui::_DXG_COLOR _color)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_FILL_RECT));
			r_.Put(_rect);
			r_.Put(_color.argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->fillRect_(_rect, _color);
	}

	void C_DRAW_CONTEXT_D2D::fillRect_(const dxgui::_DXG_RECT& _rect, dxgui::_DXG_COLOR _color)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		m_pDC->FillRectangle(
			D2D1::RectF(_rect.x, _rect.y, _rect.x + _rect.w, _rect.y + _rect.h), pB);
	}

	void C_DRAW_CONTEXT_D2D::DrawRectOutline(dxgui::_DXG_RECT _rect, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_RECT_OUTLINE));
			r_.Put(_rect);
			r_.Put(_color.argb);
			r_.Put(_fThickness);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->drawRectOutline_(_rect, _color, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::drawRectOutline_(const dxgui::_DXG_RECT& _rect, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		m_pDC->DrawRectangle(
			D2D1::RectF(_rect.x, _rect.y, _rect.x + _rect.w, _rect.y + _rect.h), pB, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::DrawLine(dxgui::_DXG_POINT _a, dxgui::_DXG_POINT _b, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_LINE));
			r_.Put(_a);
			r_.Put(_b);
			r_.Put(_color.argb);
			r_.Put(_fThickness);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->drawLine_(_a, _b, _color, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::drawLine_(dxgui::_DXG_POINT _a, dxgui::_DXG_POINT _b, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		m_pDC->DrawLine(D2D1::Point2F(_a.x, _a.y), D2D1::Point2F(_b.x, _b.y), pB, _fThickness);
	}

	// 라운드 사각형 - D2D 네이티브. 반경은 min(w,h)/2 로 클램프(그 값 = pill/캡슐).
	void C_DRAW_CONTEXT_D2D::FillRoundRect(dxgui::_DXG_RECT _rect, float _fRadius, dxgui::_DXG_COLOR _color)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_FILL_ROUND_RECT));
			r_.Put(_rect);
			r_.Put(_fRadius);
			r_.Put(_color.argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->fillRoundRect_(_rect, _fRadius, _color);
	}

	void C_DRAW_CONTEXT_D2D::fillRoundRect_(const dxgui::_DXG_RECT& _rect, float _fRadius, dxgui::_DXG_COLOR _color)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		const float fMax = 0.5f * ((_rect.w < _rect.h) ? _rect.w : _rect.h);
		const float fR = (_fRadius > fMax) ? fMax : _fRadius;
		m_pDC->FillRoundedRectangle(
			D2D1::RoundedRect(
				D2D1::RectF(_rect.x, _rect.y, _rect.x + _rect.w, _rect.y + _rect.h), fR, fR), pB);
	}

	void C_DRAW_CONTEXT_D2D::DrawRoundRectOutline(dxgui::_DXG_RECT _rect, float _fRadius,
		dxgui::_DXG_COLOR _color, float _fThickness)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_ROUND_RECT_OUTLINE));
			r_.Put(_rect);
			r_.Put(_fRadius);
			r_.Put(_color.argb);
			r_.Put(_fThickness);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->drawRoundRectOutline_(_rect, _fRadius, _color, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::drawRoundRectOutline_(const dxgui::_DXG_RECT& _rect, float _fRadius,
		dxgui::_DXG_COLOR _color, float _fThickness)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		const float fMax = 0.5f * ((_rect.w < _rect.h) ? _rect.w : _rect.h);
		const float fR = (_fRadius > fMax) ? fMax : _fRadius;
		m_pDC->DrawRoundedRectangle(
			D2D1::RoundedRect(
				D2D1::RectF(_rect.x, _rect.y, _rect.x + _rect.w, _rect.y + _rect.h), fR, fR),
			pB, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::PushClipRect(dxgui::_DXG_RECT _rect)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_PUSH_CLIP));
			r_.Put(_rect);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->pushClipRect_(_rect);
	}

	void C_DRAW_CONTEXT_D2D::pushClipRect_(const dxgui::_DXG_RECT& _rect)
	{
		if (m_pDC != nullptr)
		{
			m_pDC->PushAxisAlignedClip(
				D2D1::RectF(_rect.x, _rect.y, _rect.x + _rect.w, _rect.y + _rect.h),
				D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
		}
	}

	void C_DRAW_CONTEXT_D2D::PopClipRect()
	{
		if (m_bRecording)
		{
			const uint8_t uOp = REC_POP_CLIP;
			this->recBytes_(&uOp, sizeof(uOp));
			return;
		}
		this->popClipRect_();
	}

	void C_DRAW_CONTEXT_D2D::popClipRect_()
	{
		if (m_pDC != nullptr) { m_pDC->PopAxisAlignedClip(); }
	}

	void C_DRAW_CONTEXT_D2D::FillQuad(const dxgui::_DXG_POINT _pts[4], dxgui::_DXG_COLOR _color)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_FILL_QUAD));
			for (int i = 0; i < 4; ++i) { r_.Put(_pts[i]); }
			r_.Put(_color.argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->fillQuad_(_pts, _color);
	}

	void C_DRAW_CONTEXT_D2D::fillQuad_(const dxgui::_DXG_POINT _pts[4], dxgui::_DXG_COLOR _color)
	{
		const D2D1_POINT_2F p[4] = {
			D2D1::Point2F(_pts[0].x, _pts[0].y), D2D1::Point2F(_pts[1].x, _pts[1].y),
			D2D1::Point2F(_pts[2].x, _pts[2].y), D2D1::Point2F(_pts[3].x, _pts[3].y),
		};
		fillPolygon_(p, 4, _color.argb);
	}

	void C_DRAW_CONTEXT_D2D::FillTriangle(const dxgui::_DXG_POINT _pts[3], dxgui::_DXG_COLOR _color)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_FILL_TRIANGLE));
			for (int i = 0; i < 3; ++i) { r_.Put(_pts[i]); }
			r_.Put(_color.argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->fillTriangle_(_pts, _color);
	}

	void C_DRAW_CONTEXT_D2D::fillTriangle_(const dxgui::_DXG_POINT _pts[3], dxgui::_DXG_COLOR _color)
	{
		const D2D1_POINT_2F p[3] = {
			D2D1::Point2F(_pts[0].x, _pts[0].y), D2D1::Point2F(_pts[1].x, _pts[1].y),
			D2D1::Point2F(_pts[2].x, _pts[2].y),
		};
		fillPolygon_(p, 3, _color.argb);
	}

	void C_DRAW_CONTEXT_D2D::FillCircle(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_FILL_CIRCLE));
			r_.Put(_c);
			r_.Put(_fRadius);
			r_.Put(_color.argb);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->fillCircle_(_c, _fRadius, _color);
	}

	void C_DRAW_CONTEXT_D2D::fillCircle_(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		m_pDC->FillEllipse(D2D1::Ellipse(D2D1::Point2F(_c.x, _c.y), _fRadius, _fRadius), pB);
	}

	void C_DRAW_CONTEXT_D2D::DrawCircle(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		if (m_bRecording)
		{
			_REC_BUF r_;
			r_.Put(static_cast<uint8_t>(REC_DRAW_CIRCLE));
			r_.Put(_c);
			r_.Put(_fRadius);
			r_.Put(_color.argb);
			r_.Put(_fThickness);
			this->recBytes_(r_.b, r_.n);
			return;
		}
		this->drawCircle_(_c, _fRadius, _color, _fThickness);
	}

	void C_DRAW_CONTEXT_D2D::drawCircle_(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness)
	{
		ID2D1SolidColorBrush* pB = brush_(_color.argb);
		if (m_pDC == nullptr || pB == nullptr) { return; }
		m_pDC->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(_c.x, _c.y), _fRadius, _fRadius), pB, _fThickness);
	}

	//------------------------------------------------------------------------------------------------
	// 입력 조회
	//------------------------------------------------------------------------------------------------
	bool C_DRAW_CONTEXT_D2D::IsMouseClicked(dxgui::E_DXG_MOUSE_BUTTON _btn) const
	{
		if (m_bCapture) { return false; }
		const int i = static_cast<int>(_btn);
		return (i >= 0 && i < 3) && !m_bPrevDown[i] && m_bDown[i];
	}

	bool C_DRAW_CONTEXT_D2D::IsMouseDown(dxgui::E_DXG_MOUSE_BUTTON _btn) const
	{
		if (m_bCapture) { return false; }
		const int i = static_cast<int>(_btn);
		return (i >= 0 && i < 3) && m_bDown[i];
	}

	bool C_DRAW_CONTEXT_D2D::IsMouseReleased(dxgui::E_DXG_MOUSE_BUTTON _btn) const
	{
		if (m_bCapture) { return false; }
		const int i = static_cast<int>(_btn);
		return (i >= 0 && i < 3) && m_bPrevDown[i] && !m_bDown[i];
	}

	bool C_DRAW_CONTEXT_D2D::IsKeyPressed(int _nVK) const
	{
		return (_nVK >= 0 && _nVK < 256) && m_bKey[_nVK];
	}
}
