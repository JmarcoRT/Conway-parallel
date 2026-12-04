#include "interactive_app.hpp"

namespace conway::app {

using ftxui::Elements;

// Redraws while the home screen is visible, so that its board keeps moving.
void InteractiveApp::startHomeTicker() {
    const char* animation = std::getenv("CONWAY_ANIMATION");
    if (animation && std::string_view(animation) == "0") return;
    homeTicker_ = std::jthread([this](std::stop_token token) {
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!wake.wait_for(lock, token, LifeBackdrop::period, [] { return false; }) && !token.stop_requested())
            if (homeVisible_) screen_.PostEvent(Event::Custom);
    });
}

Element InteractiveApp::renderMainMenu(int menuWidth, int height, int& naturalHeight, bool allowDescriptions) {
    // Only presentation lives here. The existing Menu still owns selection
    // and dispatch; headings and descriptions never introduce focus stops.
    const bool framed=height>=14;
    const int chrome=framed?4:0; // borders, title and title separator
    const int baseHeight=static_cast<int>(mainItems_.size())+4;
    const int descriptionRows=static_cast<int>(mainItems_.size())-1;
    const bool descriptions=allowDescriptions && menuWidth>=50 && height>=chrome+baseHeight+descriptionRows;
    naturalHeight=chrome+baseHeight+(descriptions?descriptionRows:0);
    const bool sectionGaps=height>=naturalHeight+2;
    if(sectionGaps)naturalHeight+=2;
    const bool verticalPadding=framed && height>=naturalHeight+2;
    if(verticalPadding)naturalHeight+=2;
    const int margin=menuWidth>=80?2:menuWidth>=46?1:0;
    const std::array<std::string,7> help{"Comprender cómo calcula cada motor","Conectar equipos por MPI","Comparar rendimiento y escalabilidad",
        "Explorar, reproducir y elegir un patrón","Secuencial, OpenMP o MPI","Recursos según el motor",""};
    const auto primary=ftxui::Color::RGB(25,32,38);
    const auto secondary=ftxui::Color::RGB(168,180,188);
    const auto selectedSecondary=ftxui::Color::RGB(40,55,65);
    std::vector<Element> rows;
    if(verticalPadding)rows.push_back(ftxui::text(""));
    for(int i=0;i<static_cast<int>(mainItems_.size());++i) {
        const auto item=static_cast<MainItem>(i);
        if(item==MainItem::Didactic || item==MainItem::Catalog || item==MainItem::Engine) {
            if(item!=MainItem::Didactic && sectionGaps)rows.push_back(ftxui::text(""));
            rows.push_back(heading(item==MainItem::Didactic?"MODOS PRINCIPALES":
                item==MainItem::Catalog?"EXPLORAR PATRONES":"CONFIGURACIÓN"));
        }
        if(item==MainItem::Exit)rows.push_back(ftxui::separator());
        const bool selected=state_.mainSelection==i;
        auto name=ftxui::text(std::string(selected?"> ":"  ")+mainItems_[i])|ftxui::bold;
        if(colorsEnabled() && selected)name=name|ftxui::color(primary);
        std::vector<Element> lines{std::move(name)};
        if(descriptions && !help[i].empty()) {
            auto description=ftxui::text("    "+help[i]);
            if(colorsEnabled())description=description|ftxui::color(selected?selectedSecondary:secondary);
            else if(!selected)description=description|ftxui::dim;
            lines.push_back(std::move(description));
        }
        auto block=ftxui::vbox(std::move(lines));
        if(selected)block=colorsEnabled()?block|ftxui::bgcolor(identityCyan()):block|ftxui::inverted;
        rows.push_back(std::move(block));
    }
    if(verticalPadding)rows.push_back(ftxui::text(""));
    auto body=ftxui::hbox({ftxui::text(std::string(margin,' ')),ftxui::vbox(std::move(rows))|ftxui::flex,
        ftxui::text(std::string(margin,' '))});
    Element menu=framed?ftxui::vbox({heading("MENÚ PRINCIPAL"),ftxui::separator(),std::move(body)})|ftxui::border:std::move(body);
    return menu|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,menuWidth);
}

// Wide terminals: menu and preview side by side, cards below. Narrower ones
// keep the centred menu and add the preview when rows are left.
Element InteractiveApp::renderMain() {
    return ui::allocatedElement([this](int width,int height) {
        const auto& label=mainItems_[std::clamp(state_.mainSelection,0,static_cast<int>(mainItems_.size())-1)];
        int natural=0;
        if(width<100 || height<14) {
            const int menuWidth=std::min(width,88);
            auto menu=renderMainMenu(menuWidth,height,natural,true);
            Elements rows{ftxui::hbox({ftxui::filler(),std::move(menu),ftxui::filler()})|
                ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,natural)};
            const int left=height-natural;
            if(left>=10 && width>=40)
                rows.push_back(ftxui::hbox({ftxui::filler(),
                    previewCard(life_,state_.mainSelection,label,menuWidth,left)|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,menuWidth),
                    ftxui::filler()})|ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,left));
            else rows.push_back(ftxui::filler());
            return ftxui::vbox(std::move(rows));
        }
        const int menuWidth=std::clamp(width*2/5,50,64);
        // The cards need some rows below the menu. Shorter windows drop the menu
        // descriptions first: the preview already explains the selected entry.
        constexpr int cardRows=7, describedRows=21, plainRows=15;
        const bool described=height>=describedRows+cardRows || height<plainRows+cardRows;
        const int menuRoom=height<plainRows+cardRows?height:
            described?std::clamp(height-11,describedRows,25):std::min(height-cardRows,19);
        auto menu=renderMainMenu(menuWidth,menuRoom,natural,described);
        const int top=std::min(height,natural);
        Elements rows{ftxui::hbox({std::move(menu),
            previewCard(life_,state_.mainSelection,label,width-menuWidth,top)})|ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,top)};
        const int left=height-top;
        if(left>=cardRows) {
            machine_.sample();
            const auto& results=results_.read(std::filesystem::current_path());
            int resultRows=0;
            for(const auto& result:results)resultRows+=static_cast<int>(result.lines.size())+2;
            // Space beyond what the cards use becomes one more strip of life.
            int cards=std::min(left,std::max(cardRows,resultRows));
            if(left-cards<6)cards=left;
            rows.push_back(ftxui::hbox({
                equipmentCard(machine_,processor_,results_.gpu(),menuWidth,cards)|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,menuWidth),
                resultsCard(results,width-menuWidth,cards)})|ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,cards));
            if(left>cards)
                rows.push_back(stripLife_.render(2,width-2,left-cards-2,std::chrono::steady_clock::now(),
                    colorsEnabled(),ui::theme::current().ascii)|ftxui::border|ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,left-cards));
        } else rows.push_back(ftxui::filler());
        return ftxui::vbox(std::move(rows));
    });
}

}
