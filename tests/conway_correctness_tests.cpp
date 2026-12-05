// Correccion del motor secuencial con toad, beacon y pulsar, y un criterio de
// equivalencia reutilizable. Block, blinker y glider se cubren en input_tests.cpp.
// Los patrones vienen de LifeWiki; los estados esperados estan escritos a mano.

#include "core/game.hpp"
#include "input/input.hpp"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// Compara el tablero completo con un patron de '0'/'1' escrito por filas.
void expectBoard(const conway::Game& game, const std::string& flat) {
    require(flat.size() == game.width() * game.height(),
            "Oraculo de prueba con tamano incorrecto");
    std::size_t alive = 0;
    for (std::size_t row = 0; row < game.height(); ++row) {
        for (std::size_t col = 0; col < game.width(); ++col) {
            const bool expected = flat[row * game.width() + col] == '1';
            require(game.isAlive(row, col) == expected,
                    "Estado de celda incorrecto en (" + std::to_string(row) +
                        ", " + std::to_string(col) + ")");
            alive += expected ? 1 : 0;
        }
    }
    require(game.aliveCount() == alive, "Conteo de celulas vivas incorrecto");
}

// Equivalentes: mismo tamano, mismas celdas y mismas vivas.
void expectEquivalent(const conway::Game& reference, const conway::Game& candidate) {
    require(reference.width() == candidate.width() &&
                reference.height() == candidate.height(),
            "Los tableros no tienen el mismo tamano");
    require(reference.generation() == candidate.generation(),
            "Los tableros no estan en la misma generacion");
    std::size_t alive = 0;
    for (std::size_t row = 0; row < reference.height(); ++row) {
        for (std::size_t col = 0; col < reference.width(); ++col) {
            require(reference.isAlive(row, col) == candidate.isAlive(row, col),
                    "Discrepancia de celda en (" + std::to_string(row) + ", " +
                        std::to_string(col) + ")");
            alive += reference.isAlive(row, col) ? 1 : 0;
        }
    }
    require(reference.aliveCount() == alive && candidate.aliveCount() == alive,
            "El conteo de celulas vivas no coincide entre ambas ejecuciones");
}

struct Suite {
    int passed = 0;
    int failed = 0;
    void test(const std::string& name, const std::function<void()>& body) {
        try {
            body();
            ++passed;
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "FAIL " << name << ": " << error.what() << '\n';
        }
    }
    int result() const {
        std::cout << "Resultado: " << passed << " PASS, " << failed << " FAIL\n";
        return failed == 0 ? 0 : 1;
    }
};

}

int main(int argc, char** argv) {
    try {
        if (argc != 2) {
            std::cerr << "Uso: conway_correctness_tests <raiz-proyecto>\n";
            return 2;
        }
        const std::string root = std::string(argv[1]) + "/";
        Suite suite;

        const std::string toadA = "000000" "001100" "010000" "000010" "001100" "000000";
        const std::string toadB = "000000" "001000" "001100" "001100" "000100" "000000";
        suite.test("toad_period_2", [&] {
            conway::Game game(loadInput(root + "patterns/toad.txt"));
            expectBoard(game, toadA);
            require(game.aliveCount() == 6, "Toad debe tener 6 celulas vivas");
            game.step();
            expectBoard(game, toadB);
            require(game.aliveCount() == 6, "Toad debe tener 6 celulas vivas en ambas fases");
            game.step();
            expectBoard(game, toadA);
            require(game.generation() == 2, "Generacion incorrecta");
        });

        const std::string beaconDense = "000000" "011000" "011000" "000110" "000110" "000000";
        const std::string beaconSparse = "000000" "011000" "010000" "000010" "000110" "000000";
        suite.test("beacon_period_2", [&] {
            conway::Game game(loadInput(root + "patterns/beacon.txt"));
            expectBoard(game, beaconDense);
            require(game.aliveCount() == 8, "Fase densa del beacon: 8 celulas");
            game.step();
            expectBoard(game, beaconSparse);
            require(game.aliveCount() == 6, "Fase dispersa del beacon: 6 celulas");
            game.step();
            expectBoard(game, beaconDense);
            require(game.generation() == 2, "Generacion incorrecta");
        });

        // Se compara el tablero completo en cada generacion; la firma de poblacion
        // 48-56-72 detecta ademas un desfase de generacion.
        const std::string pulsarGen0 =
            "00000000000000000" "00000000000000000" "00001110001110000"
            "00000000000000000" "00100001010000100" "00100001010000100"
            "00100001010000100" "00001110001110000" "00000000000000000"
            "00001110001110000" "00100001010000100" "00100001010000100"
            "00100001010000100" "00000000000000000" "00001110001110000"
            "00000000000000000" "00000000000000000";
        const std::string pulsarGen1 =
            "00000000000000000" "00000100000100000" "00000100000100000"
            "00000110001100000" "00000000000000000" "01110011011001110"
            "00010101010101000" "00000110001100000" "00000000000000000"
            "00000110001100000" "00010101010101000" "01110011011001110"
            "00000000000000000" "00000110001100000" "00000100000100000"
            "00000100000100000" "00000000000000000";
        const std::string pulsarGen2 =
            "00000000000000000" "00000000000000000" "00001100000110000"
            "00000110001100000" "00100101010100100" "00111011011011100"
            "00010101010101000" "00001110001110000" "00000000000000000"
            "00001110001110000" "00010101010101000" "00111011011011100"
            "00100101010100100" "00000110001100000" "00001100000110000"
            "00000000000000000" "00000000000000000";
        suite.test("pulsar_period_3_full_state", [&] {
            conway::Game game(loadInput(root + "patterns/pulsar.txt"));
            expectBoard(game, pulsarGen0);
            require(game.aliveCount() == 48, "Poblacion inicial del pulsar incorrecta");
            game.step();
            expectBoard(game, pulsarGen1);
            require(game.aliveCount() == 56, "Poblacion en generacion 1 incorrecta");
            game.step();
            expectBoard(game, pulsarGen2);
            require(game.aliveCount() == 72, "Poblacion en generacion 2 incorrecta");
            game.step();
            expectBoard(game, pulsarGen0);
            require(game.aliveCount() == 48, "El pulsar debe regresar a 48 celulas en la generacion 3");
            require(game.generation() == 3, "Generacion incorrecta");
        });

        // Autoconsistencia del criterio de equivalencia.
        suite.test("equivalence_helper_self_consistency", [&] {
            const auto input = loadInput(root + "patterns/pulsar.txt");
            conway::Game reference(input);
            conway::Game candidate(input);
            for (int i = 0; i < 5; ++i) {
                reference.step();
                candidate.step();
                expectEquivalent(reference, candidate);
            }
        });

        return suite.result();
    } catch (const std::exception& error) {
        std::cerr << "Error de preparacion: " << error.what() << '\n';
        return 2;
    }
}
