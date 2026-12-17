// D2DGuiContext.h: dxgui::IDrawContext 의 Direct2D 구현(C_DRAW_CONTEXT_D2D).
// DXGui 위젯/매니저가 본 구현을 통해 D2D 로 렌더. 도형/텍스트는 m_pDC(타겟 DC) 직접,
// 측정은 C_D2D_TEXT(DirectWrite), 입력은 호스트가 매 프레임 주입(폴링 모델).
// D2DWrapp 는 DXGui 추상 헤더만 의존(역방향). 매크로(DrawText->DrawTextW) 일관성 위해
// D2DDef.h(=windows.h) 를 DXGui 헤더보다 먼저 include.
#pragma once

#include "D2DDef.h"
#include <DXGui/DxgDrawContext.h>

#include <vector>
#include <string>


namespace d2d
{
	class C_D2D_DEVICE;
	class C_D2D_SWAP_TARGET;
	class C_D2D_BRUSH_CACHE;
	class C_D2D_TEXT;


	// dxgui::IDrawContext 의 D2D 백엔드. 프레임마다 Bind 후 매니저가 Render.
	class C_DRAW_CONTEXT_D2D : public dxgui::IDrawContext
	{
	private:
		// 등록 폰트 - FontHandle = 인덱스. DrawText/Measure 시 scale 곱해 DWrite 크기 산출.
		struct _FONT_ENT
		{
			std::wstring       sFace;
			float              fSize;	// 1.0 스케일 기준 DWrite em 크기
			DWRITE_FONT_WEIGHT weight;
		};
		std::vector<_FONT_ENT> m_vFonts;

		C_D2D_DEVICE*       m_pDevice;	// 팩토리(path 지오메트리)용
		ID2D1DeviceContext* m_pDC;		// 현재 프레임 타겟(비소유)
		C_D2D_BRUSH_CACHE*  m_pBrush;
		C_D2D_TEXT*         m_pText;

		// ── 입력 상태(폴링) - 호스트 WndProc 가 갱신 ──
		dxgui::_DXG_POINT m_Mouse;
		bool m_bDown[3];		// 이번 프레임 버튼 down
		bool m_bPrevDown[3];	// 직전 프레임 down (clicked/released 산출)
		bool m_bKey[256];		// 이번 프레임 VK down(에지 - NewFrame 클리어)
		bool m_bKeyHeld[256];	// VK 눌림 레벨(KEYUP 까지 유지 - Ctrl/Shift 모디파이어용)
		std::wstring m_sClipboard;	// GetClipboardText 반환 캐시
		std::wstring m_sTextInput;	// 이번 프레임 텍스트 입력(IME 결과 포함)
		float m_fWheel;			// 이번 프레임 휠 누적(노치)
		std::wstring m_sComposition;	// IME 조합중(미확정) - 호스트가 매 프레임 설정
		bool m_bCapture;		// 모달 입력 캡처(켜진 동안 마우스/휠 조회 차단)
		int  m_nFrame;			// 프레임 카운터(더블클릭 시간판정)
		int  m_nLastLDownFrame;	// 직전 좌클릭 down 프레임
		dxgui::_DXG_POINT m_LastLDownPos;
		bool m_bDblClick;		// 이번 프레임 더블클릭(좌)

		// ── 프레임 기록 - 출력 op 인자 스트림이 직전 표시 프레임과 같으면 BeginDraw/EndDraw/Present 를 건너뛴다 ──
		// CEILING: 기록 버퍼 = 창마다 그리기 기록 약 2프레임분(cur+prev)의 메모리. 판정 단위가 프레임 전체라
		//          한 픽셀만 달라도 창 전체를 다시 그린다. 병목 시 영역별 기록·부분 갱신으로 상향.
		enum E_REC_OP : uint8_t
		{
			REC_CLEAR = 1,
			REC_TEXT,
			REC_FILL_RECT,
			REC_RECT_OUTLINE,
			REC_LINE,
			REC_FILL_ROUND_RECT,
			REC_ROUND_RECT_OUTLINE,
			REC_PUSH_CLIP,
			REC_POP_CLIP,
			REC_FILL_QUAD,
			REC_FILL_TRIANGLE,
			REC_FILL_CIRCLE,
			REC_DRAW_CIRCLE,
		};
		bool m_bRecording;		// BeginRecord~EndRecord 사이 true - 출력 op 는 그리지 않고 기록만 한다
		bool m_bForceNext;		// true 면 다음 EndRecord 는 무조건 "그려야 함"
		// 같은 프레임이어도 마지막 표시 뒤 이 시간이 지나면 한 번 실제로 그린다 - 운영체제·원격 데스크톱이 화면을
		// 다시 구성하며 무효화를 보내지 않는 경우에도 낡은 화면이 이 시간 넘게 남지 않게 하는 상한.
		static constexpr uint64_t kRecMaxSkipMs = 2000;
		uint64_t m_nRecCommitMs;	// 마지막 CommitRecord(실제 표시) 시각 GetTickCount64
		std::vector<uint8_t> m_vRecCur;		// 이번 프레임 기록(용량 재사용)
		std::vector<uint8_t> m_vRecPrev;	// 직전에 표시한 프레임 기록
		std::vector<wchar_t> m_vRecText;	// Replay 문자열 복원 스크래치(정렬된 NUL 종단 사본)
		// 마지막 CommitRecord 시점의 D3D 디바이스 - 비교용 주소만(참조 미보유). 교체 뒤 같은 주소가 재사용되면
		// 놓칠 수 있으나 kRecMaxSkipMs 안에 다시 그려진다.
		const ID3D11Device* m_pRecDevice;

		void recBytes_(const void* _pBytes, size_t _nBytes);	// m_vRecCur 끝에 원시 바이트 추가
		void replayBuf_(const std::vector<uint8_t>& _vRec);		// 기록 버퍼 하나를 순서대로 실제 D2D 로 그린다(Replay·갈무리 공용)

		// 출력 op 의 실제 D2D 호출 본체. 비기록 시 공개 op 가 곧바로 부르고, Replay 가 기록을 풀어 부른다.
		void clear_(uint32_t _argb);
		void drawText_(dxgui::FontHandle _hFont, dxgui::_DXG_POINT _pos,
			const wchar_t* _pText, dxgui::_DXG_COLOR _color, float _fScale);
		void fillRect_(const dxgui::_DXG_RECT& _rect, dxgui::_DXG_COLOR _color);
		void drawRectOutline_(const dxgui::_DXG_RECT& _rect, dxgui::_DXG_COLOR _color, float _fThickness);
		void drawLine_(dxgui::_DXG_POINT _a, dxgui::_DXG_POINT _b, dxgui::_DXG_COLOR _color, float _fThickness);
		void fillRoundRect_(const dxgui::_DXG_RECT& _rect, float _fRadius, dxgui::_DXG_COLOR _color);
		void drawRoundRectOutline_(const dxgui::_DXG_RECT& _rect, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness);
		void pushClipRect_(const dxgui::_DXG_RECT& _rect);
		void popClipRect_();
		void fillQuad_(const dxgui::_DXG_POINT _pts[4], dxgui::_DXG_COLOR _color);
		void fillTriangle_(const dxgui::_DXG_POINT _pts[3], dxgui::_DXG_COLOR _color);
		void fillCircle_(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color);
		void drawCircle_(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness);

		ID2D1SolidColorBrush* brush_(uint32_t _argb);
		IDWriteTextFormat*    fmt_(dxgui::FontHandle _h, float _fScale);
		void fillPolygon_(const D2D1_POINT_2F* _pPts, UINT _uCount, uint32_t _argb);

	public:
		C_DRAW_CONTEXT_D2D();

		// 프레임 바인드(타겟 DC 갱신). _pTarget 은 BeginDraw 상태여야 한다.
		void Bind(C_D2D_DEVICE* _pDevice, C_D2D_SWAP_TARGET* _pTarget,
			C_D2D_BRUSH_CACHE* _pBrush, C_D2D_TEXT* _pText);
		// 타겟 DC 를 직접 받는 바인드(오프스크린 시험용). _pDC 는 호출자가 BeginDraw 한다.
		void Bind(C_D2D_DEVICE* _pDevice, ID2D1DeviceContext* _pDC,
			C_D2D_BRUSH_CACHE* _pBrush, C_D2D_TEXT* _pText);

		// ── 프레임 기록(호스트 render_ 전용) ──
		// Bind 직후 호출: 기록 시작. 헤더 = 타겟 픽셀 크기 + DPI. 이후 출력 op 는 기록만 하고 D2D 를 부르지 않는다.
		void BeginRecord(uint32_t _uPxW, uint32_t _uPxH, float _fDpi);
		// 기록 종료. true = 그려야 함(강제·첫 프레임·크기/DPI/내용 변화·디바이스 교체), false = 직전 표시 프레임과 같음.
		bool EndRecord();
		// 기록한 op 를 순서대로 실제 D2D 로 그린다. 타겟의 BeginDraw~EndDraw 사이에서 호출.
		void Replay();
		// 표시(Present) 성공 뒤 호출: 이번 기록을 직전 프레임으로 승격.
		void CommitRecord();
		// 다음 EndRecord 를 무조건 true 로(리사이즈·표시 실패 등으로 화면 내용을 보장 못 할 때).
		void InvalidateRecord() { m_bForceNext = true; }

		// ── 표시 프레임 갈무리(주문 스냅숏, UI 스레드 전용) ──
		// 직전에 표시한 프레임(CommitRecord 로 승격된 기록)의 머리 - 픽셀 크기·DPI·표시 뒤 경과 ms. 기록이 없으면 false
		bool ShownHeader(uint32_t* _pW, uint32_t* _pH, float* _pDpi, long long* _pAgeMs) const;
		// 직전에 표시한 프레임을 오프스크린 대상에 다시 그려 CPU 읽기 비트맵(CPU_READ|CANNOT_DRAW)으로 복사한다. 맵은 호출자가 한다.
		// _pDC = 그 창의 장치 문맥(BeginDraw 밖). _pCropPx = 자를 픽셀 사각형(nullptr = 전체).
		// S_FALSE = 기록 없음 또는 1x1 이하, E_POINTER = _pDC/_ppOut 이 nullptr. 실패해도 _pDC 의 대상·DPI 와 바인드 DC 는 원래대로 되돌린다
		HRESULT CaptureShownToCpu(ID2D1DeviceContext* _pDC, const D2D1_RECT_U* _pCropPx, ID2D1Bitmap1** _ppOut);

		// 타겟 클리어(프레임 시작). IDrawContext 위젯 프리미티브 아님 - 호스트 프레임 op.
		void Clear(uint32_t _argb);

		// ── 입력 주입(호스트) ──
		void SetMousePos(float _x, float _y) { m_Mouse.x = _x; m_Mouse.y = _y; }
		void SetMouseButton(dxgui::E_DXG_MOUSE_BUTTON _btn, bool _bDown);
		void SetKey(int _nVK, bool _bDown);
		void PushTextInput(const wchar_t* _pText);	// WM_CHAR/IME 결과 누적
		void AddWheel(float _fNotches) { m_fWheel += _fNotches; }	// WM_MOUSEWHEEL(+위/-아래)
		void SetComposition(const wchar_t* _p) { m_sComposition = (_p != nullptr) ? _p : L""; }	// IME 조합중
		// 프레임 경계 - 매니저 Render 직후 호출: prevDown=down, 키/텍스트 큐 클리어.
		void NewFrame();

		// ── dxgui::IDrawContext ──
		void BeginFrame() override {}
		void EndFrame() override {}

		dxgui::FontHandle RegisterFont(const wchar_t* _pFace, uint32_t _uPxHeight, bool _bBold) override;
		dxgui::_DXG_SIZE  MeasureText(dxgui::FontHandle _hFont, const wchar_t* _pText, float _fScale) override;
		float             GetFontHeight(dxgui::FontHandle _hFont, float _fScale) override;
		void DrawText(dxgui::FontHandle _hFont, dxgui::_DXG_POINT _pos,
			const wchar_t* _pText, dxgui::_DXG_COLOR _color, float _fScale) override;

		void FillRect(dxgui::_DXG_RECT _rect, dxgui::_DXG_COLOR _color) override;
		void DrawRectOutline(dxgui::_DXG_RECT _rect, dxgui::_DXG_COLOR _color, float _fThickness) override;
		void DrawLine(dxgui::_DXG_POINT _a, dxgui::_DXG_POINT _b, dxgui::_DXG_COLOR _color, float _fThickness) override;
		void FillRoundRect(dxgui::_DXG_RECT _rect, float _fRadius, dxgui::_DXG_COLOR _color) override;
		void DrawRoundRectOutline(dxgui::_DXG_RECT _rect, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness) override;
		void PushClipRect(dxgui::_DXG_RECT _rect) override;
		void PopClipRect() override;

		void FillQuad(const dxgui::_DXG_POINT _pts[4], dxgui::_DXG_COLOR _color) override;
		void FillTriangle(const dxgui::_DXG_POINT _pts[3], dxgui::_DXG_COLOR _color) override;
		void FillCircle(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color) override;
		void DrawCircle(dxgui::_DXG_POINT _c, float _fRadius, dxgui::_DXG_COLOR _color, float _fThickness) override;

		void SetInputCapture(bool _bCapture) override { m_bCapture = _bCapture; }

		dxgui::_DXG_POINT GetMousePos() const override { return m_Mouse; }
		bool IsMouseHovered(dxgui::_DXG_RECT _rect) const override
		{
			return !m_bCapture && _rect.Contains(m_Mouse.x, m_Mouse.y);
		}
		bool IsMouseClicked(dxgui::E_DXG_MOUSE_BUTTON _btn) const override;
		bool IsMouseDoubleClicked(dxgui::E_DXG_MOUSE_BUTTON _btn) const override
		{
			return !m_bCapture && (_btn == dxgui::DXG_MOUSE_LEFT) && m_bDblClick;
		}
		bool IsMouseDown(dxgui::E_DXG_MOUSE_BUTTON _btn) const override;
		bool IsMouseReleased(dxgui::E_DXG_MOUSE_BUTTON _btn) const override;
		bool IsKeyPressed(int _nVK) const override;
		bool IsKeyDown(int _nVK) const override
		{
			return (_nVK >= 0 && _nVK < 256) && m_bKeyHeld[_nVK];
		}
		void SetClipboardText(const wchar_t* _pText) override;
		const wchar_t* GetClipboardText() override;
		const wchar_t* PollTextInput() const override
		{
			return m_sTextInput.empty() ? nullptr : m_sTextInput.c_str();
		}
		float GetWheelDelta() const override { return m_bCapture ? 0.0f : m_fWheel; }
		const wchar_t* PollComposition() const override
		{
			return m_sComposition.empty() ? nullptr : m_sComposition.c_str();
		}
	};
}
