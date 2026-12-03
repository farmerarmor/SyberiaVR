#include "ShaderHunterGuard.h"
#include "ShaderHunterProtocol.h"
#include "ShaderHunterSave.h"
#include "ShaderHunterControls.h"
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <filesystem>
#include <share.h>
#include <utility>
#include <vector>
#include <string>
#include <algorithm>
#include <cstring>

namespace {
using namespace syberia::hunter;
enum {Toggle=101,DisableNext,Undo,Restore,Half,Invert,Flag,Previous,Next,Through,SaveProfile,OnlyUsed,ResetCounts,Filter=120};
Entry* entries{};KeyRepeat repeat;
std::filesystem::path toolRoot;
HWND window{},list{},filter{},status{},selection{},restoreButton{};Shared* shared{};HANDLE mapping{},game{};DWORD gamePid{};
HWND usedFilter{};std::vector<uint32_t> membership;
const wchar_t* restoreKey=L"Num0";
uint32_t initialSelection{},previewId{};int initialFilter=2;bool keepState{};
uint32_t expectedFlags{};
int sortColumn{};bool sortDescending{},sortDirty=true;
HFONT font{};FILE* journal{};bool refreshing{};unsigned seenCount=~0u;int seenFilter=-1;
std::vector<uint32_t> visible;
using Changes=std::vector<std::pair<uint32_t,uint32_t>>;
struct ChangeGroup {Changes changes;uint32_t previewBefore;};std::vector<ChangeGroup> history;
uint32_t Selected(){int row=ListView_GetNextItem(list,-1,LVNI_SELECTED);return row>=0 && size_t(row)<visible.size()?visible[row]:0;}
void Select(uint32_t id){for(size_t i=0;i<visible.size();i++)if(visible[i]==id){ListView_SetItemState(list,int(i),LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);ListView_EnsureVisible(list,int(i),FALSE);break;}}
uint32_t Adjacent(bool forward){if(visible.empty())return 0;int row=ListView_GetNextItem(list,-1,LVNI_SELECTED);int next=row+(forward?1:-1);if(next<0)next=int(visible.size())-1;if(next>=int(visible.size()))next=0;return visible[next];}
void CountDisabled(){uint32_t n=0;for(uint32_t i=0;i<shared->count.load();i++)if(entries[i].disabled.load())++n;shared->disabledCount=n;}
void Log(const char* action,uint32_t id){if(journal){fprintf(journal,"tick=%llu action=%s selected=%u disabled=%u\n",GetTickCount64(),action,id,shared->disabledCount.load());fflush(journal);}}
void RestoreAll(){for(uint32_t i=0;i<shared->count.load();i++)entries[i].disabled=0;shared->disabledCount=0;history.clear();previewId=0;Log("restoreAll",Selected());}
void SavedDefaults(){for(uint32_t i=0;i<shared->count.load();i++)entries[i].disabled=entries[i].saved.load();CountDisabled();history.clear();previewId=0;Log("savedDefaults",Selected());}
void Apply(Changes changes,const char* action){
    if(changes.empty())return;for(auto [id,previous]:changes)entries[id-1].disabled=previous?0:1;
    history.push_back({std::move(changes),previewId});if(history.size()>128)history.erase(history.begin());CountDisabled();Log(action,Selected());
}
void SortVisible(){
    struct Key {uint32_t id,stage,state;uint64_t hash,uses;};std::vector<Key> keys;keys.reserve(visible.size());
    for(auto id:visible){auto& e=entries[id-1];keys.push_back({id,e.stage,e.disabled.load()?0u:1u,e.hash,e.uses.load()});}
    std::sort(keys.begin(),keys.end(),[](const Key& a,const Key& b){
        int comparison=0;
        auto compare=[](auto x,auto y){return x<y?-1:x>y?1:0;};
        switch(sortColumn){
        case 0:comparison=compare(a.id,b.id);break;
        case 1:comparison=strcmp(StageName(a.stage),StageName(b.stage));break;
        case 2:comparison=compare(a.state,b.state);break;
        case 3:comparison=compare(a.hash,b.hash);break;
        case 4:comparison=compare(a.uses,b.uses);break;
        }
        if(comparison)return sortDescending?comparison>0:comparison<0;
        return a.id<b.id;
    });
    for(size_t i=0;i<keys.size();i++)visible[i]=keys[i].id;
    auto header=ListView_GetHeader(list);
    for(int column=0;column<5;column++){HDITEMW item{};item.mask=HDI_FORMAT;Header_GetItem(header,column,&item);item.fmt&=~(HDF_SORTUP|HDF_SORTDOWN);if(column==sortColumn)item.fmt|=sortDescending?HDF_SORTDOWN:HDF_SORTUP;Header_SetItem(header,column,&item);}
}
void Update(){
    CountDisabled();
    refreshing=true;auto selected=Selected();if(!selected && initialSelection){selected=initialSelection;initialSelection=0;}const int stage=int(SendMessageW(filter,CB_GETCURSEL,0,0));auto n=shared->count.load(std::memory_order_acquire);
    std::vector<uint32_t> wanted;bool onlyUsed=SendMessageW(usedFilter,BM_GETCHECK,0,0)==BST_CHECKED;
    for(uint32_t i=0;i<n;++i){auto& e=entries[i];if(stage>0&&e.stage!=uint32_t(stage-1))continue;if(onlyUsed&&!e.uses.load()&&!e.disabled.load()&&!e.saved.load())continue;wanted.push_back(e.id);}
    if(n!=seenCount || stage!=seenFilter || sortDirty || wanted!=membership){
        visible.clear();ListView_DeleteAllItems(list);
        visible=wanted;membership=std::move(wanted);
        SortVisible();
        for(size_t row=0;row<visible.size();row++){wchar_t text[40]{};swprintf_s(text,L"%u",visible[row]);LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=int(row);item.pszText=text;ListView_InsertItem(list,&item);}
        seenCount=n;seenFilter=stage;sortDirty=false;if(selected)Select(selected);if(!Selected() && !visible.empty())Select(visible[0]);
    }
    for(size_t row=0;row<visible.size();row++){auto& e=entries[visible[row]-1];wchar_t text[90]{};
        swprintf_s(text,L"%S",StageName(e.stage));ListView_SetItemText(list,int(row),1,text);
        swprintf_s(text,e.disabled.load()?(e.saved.load()?L"Saved fix":L"DISABLED"):L"Original");ListView_SetItemText(list,int(row),2,text);
        if(e.hash)swprintf_s(text,L"%016llx",e.hash);else wcscpy_s(text,L"session ID only");ListView_SetItemText(list,int(row),3,text);
        swprintf_s(text,L"%llu",e.uses.load());ListView_SetItemText(list,int(row),4,text);
        ListView_SetCheckState(list,int(row),e.disabled.load()!=0);
    }
    wchar_t text[256]{};swprintf_s(text,L"%u shaders | %u disabled | skipped draws %llu / dispatches %llu | flags saved %u",n,shared->disabledCount.load(),shared->skippedDraws.load(),shared->skippedDispatches.load(),shared->flagsSaved.load());SetWindowTextW(status,text);
    selected=Selected();if(selected){auto& e=entries[selected-1];swprintf_s(text,L"#%u %S — %s | checked = disabled | Restore: %s",selected,StageName(e.stage),e.disabled.load()?L"DISABLED":L"original",restoreKey);}else swprintf_s(text,L"Waiting for game shaders. Restore: %s",restoreKey);SetWindowTextW(selection,text);
    refreshing=false;
}
void Action(unsigned action){
    if(action!=Previous&&action!=Next)repeat.Stop();
    auto id=Selected();
    if(action==ResetCounts){auto count=ResetUses(shared);sortDirty=true;Log("resetUseCounts",id);if(journal){fprintf(journal,"resetEntries=%u\n",count);fflush(journal);}Update();return;}
    if(action==Restore){RestoreAll();Update();return;}
    if(action==SaveProfile){if(shared->flagsSaved.load()<expectedFlags){MessageBoxW(window,L"The latest flag is still being saved. Try again in a moment.",L"Saving shader flag",MB_OK);return;}size_t saved{};std::string error;if(SaveFlagged(toolRoot,shared,saved,error)){Log("saveFlaggedProfile",id);MessageBoxW(window,L"Flagged shaders saved to ShaderBlocklist.txt. The profile applies automatically on future startup-capture launches. Num0 temporarily restores the originals while this panel is open.",L"Shader profile saved",MB_OK|MB_ICONINFORMATION);}else MessageBoxA(window,error.c_str(),"Shader profile was not saved",MB_OK|MB_ICONWARNING);return;}
    if(action==Previous || action==Next){
        auto target=Adjacent(action==Next);if(!target)return;Changes changes;
        if(previewId&&previewId!=target&&entries[previewId-1].disabled.load())changes.emplace_back(previewId,1);
        bool original=!entries[target-1].disabled.load();if(original)changes.emplace_back(target,0);
        Select(target);Apply(std::move(changes),action==Previous?"testPrevious":"testNext");previewId=original?target:0;Update();return;
    }
    if(action==Undo){if(history.empty())return;auto group=std::move(history.back());history.pop_back();for(auto [entry,previous]:group.changes)entries[entry-1].disabled=previous;previewId=group.previewBefore;CountDisabled();if(previewId)Select(previewId);else if(!group.changes.empty())Select(group.changes[0].first);Log("undo",Selected());Update();return;}
    if(action==Flag){if(id && shared->flagRequest.load()==0&&shared->flagsSaved.load()>=expectedFlags){previewId=0;expectedFlags=shared->flagsSaved.load()+1;shared->flagRequest=id;Log("flagAndKeep",id);}return;}
    Changes changes;
    if((action==Toggle || action==DisableNext) && id){auto previous=entries[id-1].disabled.load();if(action==Toggle || !previous)changes.emplace_back(id,previous);Apply(std::move(changes),action==Toggle?"toggle":"disableNext");if(action==DisableNext){previewId=0;Select(Adjacent(true));}}
    else if(action==Through){for(auto entry:visible){auto previous=entries[entry-1].disabled.load();if(!previous)changes.emplace_back(entry,previous);if(entry==id)break;}Apply(std::move(changes),"disableThrough");}
    else if(action==Half){std::vector<uint32_t> enabled;for(auto entry:visible)if(!entries[entry-1].disabled.load())enabled.push_back(entry);for(size_t i=0;i<(enabled.size()+1)/2;i++)changes.emplace_back(enabled[i],0);Apply(std::move(changes),"disableHalf");}
    else if(action==Invert){for(auto entry:visible)changes.emplace_back(entry,entries[entry-1].disabled.load());Apply(std::move(changes),"invertFilter");}
    Update();
}
LRESULT CALLBACK Procedure(HWND hwnd,UINT message,WPARAM wp,LPARAM lp){
    switch(message){
    case WM_COMMAND:if((LOWORD(wp)==Filter&&HIWORD(wp)==CBN_SELCHANGE)||LOWORD(wp)==OnlyUsed){Update();return 0;}Action(LOWORD(wp));return 0;
    case WM_HOTKEY:Action(unsigned(wp));if(wp==Previous||wp==Next)repeat.Begin(unsigned(wp),GetTickCount64());return 0;
    case WM_TIMER:if(wp==2){auto key=repeat.action==Previous?VK_NUMPAD4:VK_NUMPAD6;auto action=repeat.Poll(GetTickCount64(),(GetAsyncKeyState(key)&0x8000)!=0);if(action)Action(action);return 0;}if(WaitForSingleObject(game,0)==WAIT_OBJECT_0){DestroyWindow(hwnd);return 0;}shared->leaseUntil=GetTickCount64()+5000;Update();return 0;
    case WM_NOTIFY:{auto* header=reinterpret_cast<NMHDR*>(lp);
    if(header->hwndFrom==list && header->code==LVN_COLUMNCLICK && !refreshing){
        const auto column=reinterpret_cast<NMLISTVIEW*>(lp)->iSubItem;if(column<0 || column>=5)return 0;
        if(sortColumn==column)sortDescending=!sortDescending;else{sortColumn=column;sortDescending=column==4;}
        sortDirty=true;Update();if(journal){fprintf(journal,"sortColumn=%d descending=%d selected=%u\n",sortColumn,int(sortDescending),Selected());fflush(journal);}return 0;
    }
    if(header->hwndFrom==list && header->code==LVN_ITEMCHANGED && !refreshing){
        auto* change=reinterpret_cast<NMLISTVIEW*>(lp);
        if(change->iItem>=0 && size_t(change->iItem)<visible.size() && ((change->uOldState^change->uNewState)&LVIS_STATEIMAGEMASK)){
            auto id=visible[change->iItem];auto previous=entries[id-1].disabled.load();auto desired=ListView_GetCheckState(list,change->iItem)!=0;
            if(bool(previous)!=desired)Apply({{id,previous}},"checkbox");
        }
    }return 0;}
    case WM_CLOSE:DestroyWindow(hwnd);return 0;
    case WM_DESTROY:repeat.Stop();SavedDefaults();shared->leaseUntil=0;for(auto id:{Toggle,DisableNext,Undo,Restore,Flag,Previous,Next,ResetCounts})UnregisterHotKey(hwnd,id);KillTimer(hwnd,1);KillTimer(hwnd,2);PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
HWND Button(HINSTANCE instance,const wchar_t* label,int x,int y,int width,unsigned id){auto b=CreateWindowW(L"BUTTON",label,WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,x,y,width,28,window,reinterpret_cast<HMENU>(UINT_PTR(id)),instance,nullptr);SendMessageW(b,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);return b;}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR command,int){
    wchar_t* end{};gamePid=wcstoul(command,&end,10);if(!gamePid)return 1;
    initialSelection=wcstoul(end,&end,10);initialFilter=*end?int(wcstoul(end,&end,10)):2;keepState=wcstoul(end,&end,10)!=0;sortColumn=int(wcstoul(end,&end,10));sortDescending=wcstoul(end,nullptr,10)!=0;if(initialFilter<0 || initialFilter>6)initialFilter=0;if(sortColumn<0 || sortColumn>4)sortColumn=0;
    auto owner=CreateMutexW(nullptr,TRUE,(L"Local\\SyberiaVR.ShaderHunter.Controller."+std::to_wstring(gamePid)).c_str());if(!owner || GetLastError()==ERROR_ALREADY_EXISTS)return 2;
    game=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,gamePid);wchar_t exe[32768]{};DWORD size=_countof(exe);
    if(!game || !QueryFullProcessImageNameW(game,0,exe,&size) || !syberia::Supported(exe))return 3;
    mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,(L"Local\\SyberiaVR.ShaderHunter."+std::to_wstring(gamePid)).c_str());if(!mapping)return 4;
    shared=static_cast<Shared*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,0));entries=ShaderEntries(shared);
    if(!entries || shared->gamePid!=gamePid || shared->activation!=1)return 5;
    wchar_t own[32768]{};GetModuleFileNameW(nullptr,own,_countof(own));toolRoot=std::filesystem::path(own).parent_path();auto dir=toolRoot/(L"SyberiaShaderHunter-"+std::to_wstring(gamePid));std::filesystem::create_directories(dir);
    journal=_wfsopen((dir/L"controls.log").c_str(),L"a",_SH_DENYNO);
    INITCOMMONCONTROLSEX common{sizeof(common),ICC_LISTVIEW_CLASSES};InitCommonControlsEx(&common);
    WNDCLASSW cls{};cls.lpfnWndProc=Procedure;cls.hInstance=instance;cls.lpszClassName=L"SyberiaShaderHunterControl";cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_BTNFACE+1);RegisterClassW(&cls);
    RECT rect{0,0,650,435};AdjustWindowRectEx(&rect,WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,FALSE,WS_EX_TOPMOST|WS_EX_TOOLWINDOW);
    window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,L"Syberia Shader Hunter — all stages",WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,12,12,rect.right-rect.left,rect.bottom-rect.top,nullptr,nullptr,instance,nullptr);if(!window)return 6;
    font=CreateFontW(-15,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    status=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE,10,7,630,22,window,nullptr,instance,nullptr);
    selection=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE,10,32,480,22,window,nullptr,instance,nullptr);
    filter=CreateWindowW(L"COMBOBOX",L"",WS_CHILD|WS_VISIBLE|CBS_DROPDOWNLIST,505,29,135,210,window,reinterpret_cast<HMENU>(Filter),instance,nullptr);
    for(auto name:{L"ALL stages",L"VS",L"PS",L"CS",L"GS",L"HS",L"DS"})SendMessageW(filter,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name));SendMessageW(filter,CB_SETCURSEL,initialFilter,0);
    list=CreateWindowExW(WS_EX_CLIENTEDGE,WC_LISTVIEWW,L"",WS_CHILD|WS_VISIBLE|LVS_REPORT|LVS_SINGLESEL|LVS_SHOWSELALWAYS,10,60,630,184,window,nullptr,instance,nullptr);
    ListView_SetExtendedListViewStyle(list,LVS_EX_FULLROWSELECT|LVS_EX_CHECKBOXES|LVS_EX_DOUBLEBUFFER);
    const wchar_t* names[]={L"ID",L"Stage",L"State",L"Bytecode hash",L"Draw/dispatch uses"};int widths[]={70,55,95,170,210};
    for(int i=0;i<5;i++){LVCOLUMNW col{};col.mask=LVCF_TEXT|LVCF_WIDTH;col.pszText=const_cast<wchar_t*>(names[i]);col.cx=widths[i];ListView_InsertColumn(list,i,&col);}
    for(auto item:{status,selection,filter,list})SendMessageW(item,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    Button(instance,L"Test prev  Num4",10,252,120,Previous);Button(instance,L"Test next  Num6",135,252,110,Next);Button(instance,L"Toggle  Num5",250,252,120,Toggle);Button(instance,L"Keep hidden + next  Num7",375,252,265,DisableNext);
    Button(instance,L"Disable half",10,288,120,Half);Button(instance,L"Invert filter",135,288,110,Invert);Button(instance,L"Undo  Num8",250,288,120,Undo);restoreButton=Button(instance,L"RESTORE ALL  Num0",375,288,265,Restore);
    Button(instance,L"Flag + keep  Num9",10,324,235,Flag);Button(instance,L"Disable through selected",250,324,220,Through);Button(instance,L"Restore all",475,324,165,Restore);
    usedFilter=CreateWindowW(L"BUTTON",L"Only shaders used since reset",WS_CHILD|WS_VISIBLE|BS_AUTOCHECKBOX,10,360,350,28,window,reinterpret_cast<HMENU>(OnlyUsed),instance,nullptr);SendMessageW(usedFilter,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);SendMessageW(usedFilter,BM_SETCHECK,BST_CHECKED,0);
    Button(instance,L"Reset use counts  Num1",375,360,265,ResetCounts);
    auto save=Button(instance,shared->version==1?L"Saving a stable profile needs startup capture":L"Save flagged shaders for future launches",10,396,630,SaveProfile);if(shared->version==1)EnableWindow(save,FALSE);
    struct Key{int id;UINT modifiers,key;};const Key keys[]={{Previous,0,VK_NUMPAD4},{Next,0,VK_NUMPAD6},{Toggle,0,VK_NUMPAD5},{DisableNext,0,VK_NUMPAD7},{Undo,0,VK_NUMPAD8},{Flag,0,VK_NUMPAD9},{Restore,0,VK_NUMPAD0},{ResetCounts,0,VK_NUMPAD1}};
    for(auto key:keys){auto ok=RegisterHotKey(window,key.id,key.modifiers|MOD_NOREPEAT,key.key);
        if(!ok && key.id==Restore){ok=RegisterHotKey(window,key.id,MOD_CONTROL|MOD_NOREPEAT,VK_NUMPAD0);restoreKey=L"Ctrl+Num0";
            if(!ok){ok=RegisterHotKey(window,key.id,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,'R');restoreKey=L"Ctrl+Shift+R";}
            if(!ok)restoreKey=L"Restore All button";
        }
        if(journal)fprintf(journal,"hotkey=%d registered=%d\n",key.id,int(ok));
    }
    std::wstring restoreLabel=L"RESTORE ALL  "+std::wstring(restoreKey);SetWindowTextW(restoreButton,restoreLabel.c_str());
    if(keepState){CountDisabled();previewId=0;Log("resume",initialSelection);}else SavedDefaults();shared->leaseUntil=GetTickCount64()+5000;SetTimer(window,1,500,nullptr);SetTimer(window,2,25,nullptr);Update();ShowWindow(window,SW_SHOWNOACTIVATE);UpdateWindow(window);
    MSG message{};while(GetMessageW(&message,nullptr,0,0)>0){TranslateMessage(&message);DispatchMessageW(&message);}
    if(journal)fclose(journal);UnmapViewOfFile(shared);CloseHandle(mapping);CloseHandle(game);ReleaseMutex(owner);CloseHandle(owner);DeleteObject(font);return 0;
}
