#pragma once
// Include inside game_host.cpp's anonymous namespace after psp_movie.hpp.
// Declare bool psp_display_owned(); before refresh_movie_frame and guard both
// stock refresh and stock outer-loop Presentation.draw while this owner is set.
bool psp_display_owner_state=false;
bool psp_display_owned(){return psp_display_owner_state;}
int psp_present_page(int page) {
    need(page>0,"invalid PSP present source page");
    // Ordinary MJO frames present independently of the movie overlay owner.
    need(renderer&&!render_paused,"SDL display is not ready for presentation");
    const auto present_began=SDL_GetPerformanceCounter();
    const auto previous=presentation.presented;
    const auto response=majiro::pixels::command("present "+std::to_string(page)+" screen");
    need(response.rfind("OK",0)==0,response);
    if(presentation.presented==previous)presentation.redraw();
    const majiro::android_host::FrameView scene{screen_width,screen_height,&screen_rgba};
    const majiro::android_host::FrameView video{};
    const SDL_FRect rectangle{};
    if(presentation.presented==previous)need(presentation.draw(renderer,scene,video,true,false,rectangle),presentation.last_error);
    need(presentation.presented==previous+1,"SDL_RenderPresent did not publish a new page");
    present_time_us+=elapsed_us(present_began);
    // This is successful SDL submission, not Android scanout/PSP VBlank.
    return page;
}

int psp_display(lua_State* state) {
    const auto action=argument(state,1);
    if(action=="capture") {
        auto array=static_cast<jintArray>(env->CallStaticObjectMethod(bridge,
            method("pspDisplaySnapshot","()[I")));checked_java();
        need(array&&env->GetArrayLength(array)==5,"display callback snapshot missing");
        jint values[5];env->GetIntArrayRegion(array,0,5,values);env->DeleteLocalRef(array);checked_java();
        need(values[0]==0||values[0]==1,"invalid display callback readiness");
        if(render_paused){values[0]=0;values[2]=0;values[3]=0;}
        const char* names[]={"ready","vcount","clock_low","clock_high","epoch"};
        lua_newtable(state);for(int n=0;n<5;++n)number_field(state,names[n],values[n]);return 1;
    }
    if(action=="owner") {
        const auto value=psp_movie_integer(state,2);
        need(value==0||value==1,"invalid PSP display owner value");
        psp_display_owner_state=value!=0;
        if(!psp_display_owner_state) {
            // The explicit owner already completed decoder cleanup. Prevent a
            // detached stock movie slot from hiding its final retained scene.
            movie_surface_active=false;movie_sequence=-1;movie_rgba={};
            presentation.movie.invalidate();presentation.redraw();
        }
        lua_pushinteger(state,0);return 1;
    }
    if(action=="present") {
        const int page=psp_movie_integer(state,2,1);
        lua_pushinteger(state,psp_present_page(page));return 1;
    }
    throw std::runtime_error("unknown PSP display operation: "+action);
}
void psp_display_clear(){psp_display_owner_state=false;}
