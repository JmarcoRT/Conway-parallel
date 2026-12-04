#pragma once

#include "app/didactic_session.hpp"
#include "core/game.hpp"
#include "ui/board_renderer.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace conway::app {

// Cells, grids and board panels shared by the simulation and didactic screens.

// Geometria adaptable para los tableros de la visualizacion didactica.
// Mantiene el tablero cuadrado (en coordenadas logicas) y elige el
// tamano de celda mas grande que permita mostrarlo completo dentro
// del area disponible. Si no cabe, usa cell_chars = 2 (el menor) y un
// viewport con el mayor numero posible de filas y columnas.
using DidacticBoardGeometry = ui::BoardGeometry;

ftxui::Color checkerTint(const ftxui::Color& base, bool checker, bool dark);
ftxui::Element halfBlockCell(const ftxui::Color& top, const ftxui::Color& bottom);
ftxui::Element cellElement(bool alive, bool colors);
ftxui::Element cellElement(bool alive, std::size_t cell_chars, bool colors, bool checker = false);
ftxui::Color workerColor(int index);
ftxui::Color didacticCellColor(bool alive, bool revealed, std::int8_t worker_index, bool checker);
ftxui::Element didacticCellElement(bool alive, bool revealed,
                                   std::int8_t worker_index, bool colors);
ftxui::Element didacticCellElement(bool alive, bool revealed, std::int8_t worker_index,
                                   std::size_t cell_chars, bool colors, bool checker = false);
ftxui::Element gridElement(std::string value, bool colors);
std::string gridBorder(std::size_t columns, std::string_view junction,
                       std::string_view left, std::string_view right);
std::string gridBorder(std::size_t columns, std::string_view junction,
                       std::string_view left, std::string_view right, std::size_t cell_chars);
DidacticBoardGeometry computeDidacticBoardGeometry(
    std::size_t panel_inner_width, std::size_t panel_inner_height,
    std::size_t board_width, std::size_t board_height, bool halfBlocks = false);
ftxui::Element renderDidacticBoardPanel(
    const DidacticFrame& frame, const DidacticBoardGeometry& geom,
    bool is_next, bool colors, bool showViewport = true);
ftxui::Element didacticBoardBody(ftxui::Element indicator, ftxui::Element board);
std::vector<ftxui::Element> boardRows(
    const Game& game, std::size_t rows, std::size_t columns, bool colors,
    std::size_t rowOffset = 0, std::size_t columnOffset = 0, bool showViewport = true);
bool compactBoardStyle(const Game&);
ui::BoardGeometry gameBoardGeometry(const Game& game, std::size_t width, std::size_t height,
                                    bool halfBlocks);
ftxui::Element renderGameBoard(const Game& game, const ui::BoardGeometry& geom, bool colors);

}  // namespace conway::app
