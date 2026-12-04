#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace conway::mpi {

// Reparto del tablero en franjas contiguas de filas, en orden de rank. Es aritmetica
// pura, sin <mpi.h>. Las filas sobrantes van a los primeros ranks; con mas ranks que
// filas, los ultimos quedan vacios.
struct RowPartition {
    int         rank{0};
    int         size{1};
    std::size_t globalHeight{0};
    std::size_t firstRow{0};   // indice global (base 0) de la primera fila propia
    std::size_t rowCount{0};   // numero de filas propias (alto local)
    bool        weighted{false};  // franja proporcional a la capacidad del rank

    std::size_t endRow() const noexcept { return firstRow + rowCount; }  // exclusivo
    bool        empty()  const noexcept { return rowCount == 0; }
};

// Lanza std::invalid_argument si size < 1 o rank fuera de [0, size).
RowPartition partition_rows(std::size_t globalHeight, int size, int rank);

// Franjas contiguas proporcionales a los pesos, una por rank y con al menos una
// fila cada una. Con menos filas que ranks reparte como partition_rows.
// Lanza std::invalid_argument sin pesos o con algun peso fuera de [1, maxRowWeight].
inline constexpr std::uint64_t maxRowWeight = 1'000'000'000;
std::vector<RowPartition> partition_rows_weighted(std::size_t globalHeight,
                                                  std::span<const std::uint64_t> weights);

}
