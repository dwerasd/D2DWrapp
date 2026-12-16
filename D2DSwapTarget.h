// D2DSwapTarget.h: 창별 스왑체인 + Direct2D 디바이스 컨텍스트(렌더 타겟)
#pragma once

#include "D2DDef.h"


namespace d2d
{
	class C_D2D_DEVICE;

	// 창(HWND)마다 1개. flip-model 스왑체인 + D2D DeviceContext(타겟=백버퍼 비트맵).
	// 공유 C_D2D_DEVICE 위에 만들어진다. 디바이스 로스 시 RecreateAfterDeviceLost 로 재생성.
	class C_D2D_SWAP_TARGET
	{
	private:
		C_D2D_DEVICE* m_pOwner;		// 공유 디바이스(소유 아님)

		Microsoft::WRL::ComPtr<IDXGISwapChain1>     m_pSwapChain;
		Microsoft::WRL::ComPtr<ID2D1DeviceContext>  m_pDC;
		Microsoft::WRL::ComPtr<ID2D1Bitmap1>        m_pTargetBitmap;
		HANDLE m_hWaitable;			// 프레임 지연 대기 핸들(저지연 페이싱)

		HWND  m_hWnd;
		UINT  m_uWidth;
		UINT  m_uHeight;
		float m_fDpi;
		bool  m_bInDraw;
		bool  m_bLastPresentOk;	// 직전 EndDraw 의 Present 가 S_OK 였나(화면에 실제로 나갔나)

		bool createSwapChain_();
		bool createTargetBitmap_();	// 백버퍼 -> DXGI 표면 -> D2D 비트맵 -> SetTarget
		void releaseTargetBitmap_();

	public:
		C_D2D_SWAP_TARGET();
		~C_D2D_SWAP_TARGET();

		bool Initialize(C_D2D_DEVICE* _pOwner, HWND _hWnd);
		void Shutdown();

		void Resize(UINT _uWidth, UINT _uHeight);	// WM_SIZE
		void SetDpi(float _fDpi);					// WM_DPICHANGED

		// 프레임. BeginDraw 는 waitable 대기 후 BeginDraw. EndDraw 는 Present 후 반환검사.
		// EndDraw 가 false 면 디바이스 로스 - 소비자는 Owner->HandleDeviceLost() +
		// 전 SWAP_TARGET RecreateAfterDeviceLost() 후 다음 프레임 재draw.
		bool BeginDraw();
		bool EndDraw(UINT _uSync);

		void RecreateAfterDeviceLost();	// 디바이스 재생성 후 스왑체인/타겟 다시 만들기

		// BeginDraw 가 거절하지 않는 상태(DC 와 타겟 비트맵 존재) - 기록 단계에서 BeginDraw 를 미루기 위한 사전 판정
		bool IsReady() const { return m_pDC != nullptr && m_pTargetBitmap != nullptr; }
		// 직전 EndDraw 가 Present 까지 S_OK 로 마쳤나 - 아니면 그 프레임은 화면에 없다고 보고 기록을 확정하지 않는다
		bool LastPresentOk() const { return m_bLastPresentOk; }
		ID2D1DeviceContext* GetDC()     const { return m_pDC.Get(); }
		UINT  GetWidth()  const { return m_uWidth; }		// 픽셀
		UINT  GetHeight() const { return m_uHeight; }		// 픽셀
		// D2D 그리기 영역(DIP). 고DPI 에서 픽셀과 다르므로 렌더 좌표는 이걸 사용.
		D2D1_SIZE_F GetSizeDips() const { return (m_pDC != nullptr) ? m_pDC->GetSize() : D2D1::SizeF(0.0f, 0.0f); }
		HWND  GetHWND()   const { return m_hWnd; }
	};
}
