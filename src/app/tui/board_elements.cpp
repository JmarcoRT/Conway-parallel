#include "board_elements.hpp"

#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <utility>

namespace conway::app {

using ftxui::Element;

ftxui::Color checkerTint(const ftxui::Color& base, bool checker, bool dark) {
    if (!checker) return base;
    // Gamma-corrected interpolation needs different amounts for dark and
    // bright fills to keep the checkerboard difference subtle but visible.
    return dark
        ? ftxui::Color::Interpolate(0.008F, base, ftxui::Color::RGB(255, 255, 255))
        : ftxui::Color::Interpolate(0.08F, base, ftxui::Color::RGB(0, 0, 0));
}

// Two logical rows in one terminal line. The upper half uses the foreground
// colour and the lower half the background colour.
Element halfBlockCell(const ftxui::Color& top, const ftxui::Color& bottom) {
    return ftxui::text("▀") | ftxui::color(top) | ftxui::bgcolor(bottom);
}

Element cellElement(bool alive, bool colors) {
    if (!colors) {
        return ftxui::text(alive ? "▓▓" : "░░");
    }
    const auto background = alive
        ? ftxui::Color::RGB(98, 232, 137)
        : ftxui::Color::RGB(38, 49, 56);
    return ftxui::text("  ") | ftxui::bgcolor(background);
}

// Variante con ancho de celda variable. En modo color se usa
// `cell_chars` espacios como fondo; en modo monocromo se conservan
// los bloques de 2 chars para no romper la estetica de la
// visualizacion normal. El modo compacto permite una sola columna
// por celda y alterna dos tonos muy cercanos para que las celdas
// pegadas sigan siendo distinguibles.
Element cellElement(bool alive, std::size_t cell_chars, bool colors, bool checker) {
    cell_chars = std::clamp<std::size_t>(cell_chars, 1, 8);
    if (!colors) {
        if (cell_chars == 1) return ftxui::text(alive ? "█" : " ");
        return ftxui::text(alive ? "▓▓" : "░░");
    }
    const auto background = checkerTint(alive
        ? ftxui::Color::RGB(98, 232, 137)
        : ftxui::Color::RGB(38, 49, 56), checker, !alive);
    return ftxui::text(std::string(cell_chars, ' ')) | ftxui::bgcolor(background);
}

// Color de un worker para la visualizacion didactica. Mantiene el
// verde #62E889 para celulas vivas (no se usa aqui) y elige una
// paleta distinguible para el resto: cada worker tiene un color
// propio que se aplica a sus celdas reveladas (muertas) y a su
// marca en la lista inferior.
ftxui::Color workerColor(int index) {
    static const ftxui::Color palette[] = {
        ftxui::Color::RGB(0xE8, 0x9E, 0x5A),  // T0 naranja
        ftxui::Color::RGB(0x5A, 0x8F, 0xE8),  // T1 azul
        ftxui::Color::RGB(0xB4, 0x5A, 0xE8),  // T2 morado
        ftxui::Color::RGB(0xE8, 0xD8, 0x5A),  // T3 amarillo
        ftxui::Color::RGB(0x5A, 0xE8, 0xC8),  // T4 verde-azulado
        ftxui::Color::RGB(0xE8, 0x5A, 0x9E),  // T5 rosa
        ftxui::Color::RGB(0xE8, 0x5A, 0x5A),  // T6 rojo
        ftxui::Color::RGB(0x8A, 0x6A, 0xE8),  // T7 indigo
    };
    if (index < 0) return ftxui::Color::RGB(0x1F, 0x2A, 0x30);
    return palette[index % 8];
}

ftxui::Color didacticCellColor(bool alive, bool revealed,
                               std::int8_t worker_index, bool checker) {
    if(!revealed)return checkerTint(workerColor(-1),checker,true);
    const auto background=alive
        ? ftxui::Color::RGB(98,232,137)
        : workerColor(worker_index);
    return checkerTint(background,checker,!alive && worker_index<0);
}

// Celda didactica. alive siempre se pinta verde (#62E889). Las celdas
// muertas usan el color del worker que las revelo (o dim gris si
// no han sido reveladas). Asi el reparto se ve en las celdas
// muertas; las celdas vivas se distinguen por su color canonico.
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index, bool colors) {
    return didacticCellElement(alive,revealed,worker_index,2,colors);
}

// Shared by OpenMP and MPI: blank interiors, state conveyed by fill/attributes.
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index,
                             std::size_t cell_chars, bool colors, bool checker) {
    cell_chars=std::clamp<std::size_t>(cell_chars,1,8);
    auto cell=ftxui::text(std::string(cell_chars,' '));
    if(!revealed) {
        if(colors)cell=cell|ftxui::bgcolor(didacticCellColor(false,false,worker_index,checker));
        return cell|ftxui::underlined|ftxui::dim;
    }
    if(!colors)return alive?cell|ftxui::inverted:cell;
    return cell|ftxui::bgcolor(didacticCellColor(alive,true,worker_index,checker));
}

Element gridElement(std::string value, bool colors) {
    Element output = ftxui::text(std::move(value));
    return colors
        ? output | ftxui::color(ftxui::Color::RGB(88, 103, 111))
        : output;
}

std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right
) {
    std::string output(left);
    for (std::size_t column = 0; column < columns; ++column) {
        output += "──";
        if (column + 1 < columns) {
            output += junction;
        }
    }
    output += right;
    return output;
}

// Variante con ancho de celda variable: cada celda del borde se
// rellena con `cell_chars` copias del caracter "─" (U+2580 top half
// block no sirve: usamos la barra horizontal UTF-8 E2 94 80).
std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right,
    std::size_t cell_chars
) {
    if (cell_chars < 2) cell_chars = 2;
    if (cell_chars > 8) cell_chars = 8;
    static const std::string kDash = "\xE2\x94\x80";  // "─" UTF-8
    std::string dash;
    dash.reserve(cell_chars * kDash.size());
    for (std::size_t i = 0; i < cell_chars; ++i) {
        dash += kDash;
    }
    std::string output(left);
    for (std::size_t column = 0; column < columns; ++column) {
        output += dash;
        if (column + 1 < columns) {
            output += junction;
        }
    }
    output += right;
    return output;
}

// Calculo de la geometria adaptable. Si el tablero completo cabe en
// el area disponible con cell_chars >= 2, se elige el cell_chars
// mas grande posible. Si no cabe, se usa cell_chars = 2 (el menor)
// y un viewport con el mayor numero de filas/columnas que quepan.
DidacticBoardGeometry computeDidacticBoardGeometry(
    std::size_t panel_inner_width,
    std::size_t panel_inner_height,
    std::size_t board_width,
    std::size_t board_height,
    bool halfBlocks
) {
    // Same adaptive presentation as the catalogue: adjacent cells with a
    // checkerboard tint, and half-block rows when a wide/tall board would
    // otherwise dominate the didactic panel. Worker logic is untouched.
    // Reserve the outer border before choosing a viewport. The compact fitter
    // may omit its own border to fit all cells; this panel always draws one.
    if(panel_inner_width<3 || panel_inner_height<3)return {};
    auto geometry=ui::computeBoardGeometry(
        panel_inner_width-2,panel_inner_height-2,board_width,board_height,2,true,halfBlocks);
    if(geometry.visible_rows && geometry.visible_cols) {
        geometry.compact_border=true;
        geometry.compact_border_light=true;
        geometry.board_chars=geometry.visible_cols*(geometry.half_block?1:geometry.cell_chars)+2;
        geometry.board_lines=(geometry.half_block?(geometry.visible_rows+1)/2:geometry.visible_rows)+2;
    }
    return geometry;
}

// Renderiza un panel (CURRENT o NEXT) aplicando la geometria. La
// cuadrícula se centra horizontal y verticalmente dentro del area
// disponible usando ftxui::filler. Si la geometria indica viewport
// parcial, se anade la nota "Viewport: r/h filas, c/w columnas".
Element renderDidacticBoardPanel(
    const conway::app::DidacticFrame& frame,
    const DidacticBoardGeometry& geom,
    bool is_next,
    bool colors, bool showViewport
) {
    auto cellColor=[&](std::size_t r,std::size_t c) {
        const bool checker=geom.compact && ((r+c)&1U)!=0U;
        if(r>=frame.height || c>=frame.width)
            return didacticCellColor(false,true,std::int8_t{-1},checker);
        const auto index=r*frame.width+c;
        const bool alive=is_next?frame.next_alive_map[index]!=0:frame.current_alive_map[index]!=0;
        if(is_next) {
            const bool revealed=frame.revealed[index]!=0;
            return didacticCellColor(alive,revealed,revealed?frame.worker_id[index]:std::int8_t{-1},checker);
        }
        return didacticCellColor(alive,true,std::int8_t{-1},checker);
    };
    ui::BoardPrimitives primitives{
        [&](std::size_t r,std::size_t c,std::size_t cell) {
            const bool checker=geom.compact && ((r+c)&1U)!=0U;
            if(r>=frame.height || c>=frame.width)return didacticCellElement(false,true,-1,cell,colors,checker);
            const auto index=r*frame.width+c;
            const bool alive=is_next?frame.next_alive_map[index]!=0:frame.current_alive_map[index]!=0;
            if(is_next) {
                const bool revealed=frame.revealed[index]!=0;
                return didacticCellElement(alive,revealed,revealed?frame.worker_id[index]:std::int8_t{-1},cell,colors,checker);
            }
            return didacticCellElement(alive,true,-1,cell,colors,checker);
        },[&](std::string value){return gridElement(std::move(value),colors);},
        [&](std::size_t r,std::size_t bottom,std::size_t c,std::size_t) {
            const auto topColor=cellColor(r,c);
            const auto bottomColor=bottom==std::size_t(-1)
                ? didacticCellColor(false,true,std::int8_t{-1},((r+1+c)&1U)!=0U)
                : cellColor(bottom,c);
            return halfBlockCell(topColor,bottomColor);
        }};
    std::string label;
    if(showViewport && !geom.full_board_shown)label="Viewport: filas "+std::to_string(geom.row_offset+1)+"–"+
        std::to_string(geom.row_offset+geom.visible_rows)+"/"+std::to_string(frame.height)+" · col. "+
        std::to_string(geom.col_offset+1)+"–"+std::to_string(geom.col_offset+geom.visible_cols)+"/"+std::to_string(frame.width);
    return ui::renderBoardGrid(geom,frame.width,frame.height,primitives,nullptr,std::move(label));
}

// Ambos cuerpos reservan la misma cabecera y expanden el area del tablero.
Element didacticBoardBody(Element indicator, Element board) {
    return ftxui::vbox({std::move(indicator), ftxui::text(" "),
                        std::move(board) | ftxui::flex});
}

std::vector<Element> boardRows(
    const Game& game,
    std::size_t rows,
    std::size_t columns,
    bool colors, std::size_t rowOffset, std::size_t columnOffset, bool showViewport
) {
    std::vector<Element> output;
    rowOffset = std::min(rowOffset, game.height() - 1);
    columnOffset = std::min(columnOffset, game.width() - 1);
    const std::size_t visibleRows = std::min(rows, game.height() - rowOffset);
    const std::size_t visibleColumns = std::min(columns, game.width() - columnOffset);
    if (visibleRows == 0 || visibleColumns == 0) {
        return output;
    }
    output.reserve(visibleRows * 2 + 3);
    output.push_back(gridElement(
        gridBorder(visibleColumns, "┬", "┌", "┐"), colors));
    for (std::size_t row = 0; row < visibleRows; ++row) {
        std::vector<Element> cells;
        cells.reserve(visibleColumns * 2 + 1);
        cells.push_back(gridElement("│", colors));
        for (std::size_t column = 0; column < visibleColumns; ++column) {
            cells.push_back(cellElement(game.isAlive(row + rowOffset, column + columnOffset), colors));
            cells.push_back(gridElement("│", colors));
        }
        output.push_back(ftxui::hbox(std::move(cells)));
        if (row + 1 < visibleRows) {
            output.push_back(gridElement(
                gridBorder(visibleColumns, "┼", "├", "┤"), colors));
        } else {
            output.push_back(gridElement(
                gridBorder(visibleColumns, "┴", "└", "┘"), colors));
        }
    }
    if (showViewport && (visibleRows < game.height() || visibleColumns < game.width())) {
        output.push_back(ftxui::text(
            "Viewport: " + std::to_string(visibleRows) + "/" +
            std::to_string(game.height()) + " filas, " +
            std::to_string(visibleColumns) + "/" + std::to_string(game.width()) +
            " columnas") | ftxui::dim);
    }
    if (showViewport && (rowOffset || columnOffset) && !output.empty()) {
        output.back() = ftxui::text("Viewport: filas " + std::to_string(rowOffset + 1) + "–" +
            std::to_string(rowOffset + visibleRows) + "/" + std::to_string(game.height()) +
            " · col. " + std::to_string(columnOffset + 1) + "–" +
            std::to_string(columnOffset + visibleColumns) + "/" + std::to_string(game.width())) | ftxui::dim;
    }
    return output;
}

bool compactBoardStyle(const Game&) {
    // Catalogue previews use adjacent cells with a subtle checkerboard tint
    // instead of an interior grid. Other views keep their original layout.
    return true;
}

ui::BoardGeometry gameBoardGeometry(
    const Game& game,
    std::size_t width,
    std::size_t height,
    bool halfBlocks
) {
    return ui::computeBoardGeometry(
        width, height, game.width(), game.height(), 2, compactBoardStyle(game), halfBlocks);
}

Element renderGameBoard(const Game& game, const ui::BoardGeometry& geom, bool colors) {
    auto fill=[&](std::size_t r,std::size_t c) {
        const bool alive=game.isAlive(r,c);
        return checkerTint(alive
            ? ftxui::Color::RGB(98,232,137)
            : ftxui::Color::RGB(38,49,56),
            geom.compact && ((r+c)&1U)!=0U, !alive);
    };
    ui::BoardPrimitives primitives{
        [&](std::size_t r,std::size_t c,std::size_t cell) {
            const bool checker=geom.compact && ((r+c)&1U)!=0U;
            return cellElement(game.isAlive(r,c),cell,colors,checker);
        },
        [&](std::string value){return gridElement(std::move(value),colors);},
        [&](std::size_t r,std::size_t bottom,std::size_t c,std::size_t) {
            const auto topColor=fill(r,c);
            const auto bottomColor=bottom==std::size_t(-1)
                ? ftxui::Color::RGB(38,49,56)
                : fill(bottom,c);
            return halfBlockCell(topColor,bottomColor);
        }};
    return ui::renderBoardGrid(
        geom,game.width(),game.height(),primitives,nullptr,{});
}

}  // namespace conway::app
