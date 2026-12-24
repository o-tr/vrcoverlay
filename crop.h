#include <dwmapi.h>

struct Crop {
    ULONGLONG next=0;
    RECT cached{};
    SizeInt32 old{};

    RECT bounds(HWND h, SizeInt32 size) {
        RECT frame{0,0,size.Width,size.Height};
        auto now=GetTickCount64();
        if(now<next && old.Width==size.Width && old.Height==size.Height) return cached;
        old=size;
        next=now+300;
        RECT screen{},client{},result{};
        if(FAILED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&screen,sizeof screen)))
            GetWindowRect(h,&screen);
        GetClientRect(h,&client);
        MapWindowPoints(h,nullptr,reinterpret_cast<POINT*>(&client),2);
        OffsetRect(&client,-screen.left,-screen.top);
        if(!IntersectRect(&result,&frame,&client)) return cached={};
        return cached=result;
    }
};
