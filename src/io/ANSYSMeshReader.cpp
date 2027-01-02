#include "io/ANSYSMeshReader.h"

#include "core/cell_topology.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace fvm {

// ============================================================================
// Tokenizer
// ============================================================================

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Token
ANSYSMeshReader<Dim>::Tokenizer::next() {
    if (hasBuffer_) {
        hasBuffer_ = false;
        return buffer_;
    }
    return readToken();
}

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Token
ANSYSMeshReader<Dim>::Tokenizer::peek() {
    if (!hasBuffer_) {
        buffer_ = readToken();
        hasBuffer_ = true;
    }
    return buffer_;
}

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Token
ANSYSMeshReader<Dim>::Tokenizer::readToken() {
    int c;
    while (true) {
        c = in_.get();
        if (c == std::char_traits<char>::eof()) return {Token::End, ""};
        if (!std::isspace(static_cast<unsigned char>(c))) break;
    }

    if (c == '(') return {Token::LParen, "("};
    if (c == ')') return {Token::RParen, ")"};

    if (c == '"') {
        std::string s;
        while (true) {
            c = in_.get();
            if (c == std::char_traits<char>::eof()) {
                throw std::runtime_error("ANSYSMeshReader: unterminated string");
            }
            if (c == '"') break;
            s += static_cast<char>(c);
        }
        return {Token::String, s};
    }

    std::string word;
    word += static_cast<char>(c);
    while (true) {
        c = in_.get();
        if (c == std::char_traits<char>::eof()) break;
        if (std::isspace(static_cast<unsigned char>(c))) break;
        if (c == '(' || c == ')' || c == '"') {
            in_.unget();
            break;
        }
        word += static_cast<char>(c);
    }
    return classify(word);
}

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Token
ANSYSMeshReader<Dim>::Tokenizer::classify(const std::string& word) {
    if (word.empty()) return {Token::End, word};

    bool hasDot = false;
    bool hasExp = false;
    bool hasHex = false;
    std::size_t start = 0;

    if (word[0] == '-' || word[0] == '+') {
        if (word.size() == 1) return {Token::Integer, word};
        start = 1;
    }

    for (std::size_t i = start; i < word.size(); ++i) {
        char c = word[i];
        if (c == '.') hasDot = true;
        else if (c == 'e' || c == 'E') hasExp = true;
        else if (std::isxdigit(static_cast<unsigned char>(c)) && !std::isdigit(static_cast<unsigned char>(c))) {
            hasHex = true;
        }
    }

    if (hasDot || hasExp) return {Token::Real, word};
    return {Token::Integer, word};
}

// ============================================================================
// S-Expression Parser
// ============================================================================

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Section
ANSYSMeshReader<Dim>::parseGroup_(Tokenizer& tok) {
    Section sec;
    sec.code = -1;

    Token t = tok.next();
    if (t.kind != Token::LParen) {
        throw std::runtime_error("ANSYSMeshReader: expected '('");
    }

    while (true) {
        t = tok.peek();
        if (t.kind == Token::RParen) {
            tok.next();
            break;
        }
        if (t.kind == Token::LParen) {
            sec.children.push_back(parseGroup_(tok));
        } else if (t.kind == Token::End) {
            throw std::runtime_error("ANSYSMeshReader: unexpected end of file");
        } else {
            tok.next();
            sec.values.push_back(t.raw);
        }
    }

    return sec;
}

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Section
ANSYSMeshReader<Dim>::parseNode(Tokenizer& tok) {
    Section sec;

    Token t = tok.next();
    if (t.kind != Token::LParen) {
        throw std::runtime_error("ANSYSMeshReader: expected '('");
    }

    t = tok.peek();
    if (t.kind == Token::Integer) {
        tok.next();
        sec.code = parseInt(t.raw);
    }

    if (sec.code == 0) {
        int depth = 1;
        while (depth > 0) {
            t = tok.next();
            if (t.kind == Token::End) {
                throw std::runtime_error("ANSYSMeshReader: unexpected end of file in comment");
            }
            if (t.kind == Token::LParen) depth++;
            else if (t.kind == Token::RParen) depth--;
        }
        return sec;
    }

    while (true) {
        t = tok.peek();
        if (t.kind == Token::RParen) {
            tok.next();
            break;
        }
        if (t.kind == Token::LParen) {
            sec.children.push_back(parseGroup_(tok));
        } else if (t.kind == Token::End) {
            throw std::runtime_error("ANSYSMeshReader: unexpected end of file");
        } else {
            tok.next();
            sec.values.push_back(t.raw);
        }
    }

    return sec;
}

// ============================================================================
// Utility Parsers
// ============================================================================

template<std::size_t Dim>
std::size_t ANSYSMeshReader<Dim>::parseHex(const std::string& s) {
    if (s.empty()) throw std::runtime_error("ANSYSMeshReader: empty hex number");
    try {
        return std::stoul(s, nullptr, 16);
    } catch (...) {
        throw std::runtime_error("ANSYSMeshReader: invalid hex number '" + s + "'");
    }
}

template<std::size_t Dim>
double ANSYSMeshReader<Dim>::parseDouble(const std::string& s) {
    if (s.empty()) throw std::runtime_error("ANSYSMeshReader: empty double");
    try {
        return std::stod(s);
    } catch (...) {
        throw std::runtime_error("ANSYSMeshReader: invalid double '" + s + "'");
    }
}

template<std::size_t Dim>
int ANSYSMeshReader<Dim>::parseInt(const std::string& s) {
    if (s.empty()) throw std::runtime_error("ANSYSMeshReader: empty integer");
    bool isHex = false;
    std::size_t start = 0;
    if (s[0] == '-' || s[0] == '+') start = 1;
    for (std::size_t i = start; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
            isHex = true;
            break;
        }
    }
    try {
        if (isHex) return static_cast<int>(std::stoul(s, nullptr, 16));
        return std::stoi(s);
    } catch (...) {
        throw std::runtime_error("ANSYSMeshReader: invalid integer '" + s + "'");
    }
}

// ============================================================================
// Section Handlers
// ============================================================================

template<std::size_t Dim>
void ANSYSMeshReader<Dim>::handleSection(const Section& sec, ParseState& state) {
    switch (sec.code) {
        case 0:  // comment
        case 1:  // header
            break;
        case 2: {  // dimension
            if (!sec.values.empty()) {
                int dim = parseInt(sec.values[0]);
                if (dim != static_cast<int>(Dim)) {
                    throw std::runtime_error(
                        "ANSYSMeshReader: file dimension " + std::to_string(dim) +
                        " does not match expected " + std::to_string(Dim));
                }
            }
            break;
        }
        case 10: {  // nodes
            if (sec.children.size() < 2) break;
            const auto& header = sec.children[0].values;
            if (header.size() < 4) break;
            int zoneId = static_cast<int>(parseHex(header[0]));
            std::size_t firstIndex = parseHex(header[1]);
            std::size_t lastIndex = parseHex(header[2]);
            int nComponents = 0;
            if (header.size() >= 5) nComponents = parseInt(header[4]);
            if (nComponents == 0) nComponents = Dim;
            if (nComponents > static_cast<int>(Dim)) nComponents = Dim;

            std::size_t nNodes = lastIndex - firstIndex + 1;
            const auto& data = sec.children[1].values;
            std::size_t expected = nNodes * nComponents;
            if (data.size() < expected) {
                throw std::runtime_error(
                    "ANSYSMeshReader: node zone " + std::to_string(zoneId) +
                    " expected " + std::to_string(expected) +
                    " values, got " + std::to_string(data.size()));
            }

            std::size_t globalOffset = state.vertices.size();
            if (firstIndex > 0 && firstIndex - 1 != globalOffset) {
                throw std::runtime_error(
                    "ANSYSMeshReader: node zone " + std::to_string(zoneId) +
                    " first index " + std::to_string(firstIndex) +
                    " does not match expected offset " +
                    std::to_string(globalOffset + 1));
            }

            for (std::size_t i = 0; i < nNodes; ++i) {
                std::array<double, Dim> coord{};
                coord.fill(0.0);
                for (int c = 0; c < nComponents; ++c) {
                    coord[c] = parseDouble(data[i * nComponents + c]);
                }
                state.vertices.push_back(coord);
            }
            break;
        }
        case 12: {  // cells
            if (sec.children.empty()) break;
            const auto& header = sec.children[0].values;
            if (header.size() < 5) break;
            CellZone zone;
            zone.zoneId = static_cast<int>(parseHex(header[0]));
            zone.firstIndex = parseHex(header[1]);
            zone.lastIndex = parseHex(header[2]);
            zone.zoneType = parseInt(header[3]);
            zone.elementType = parseInt(header[4]);

            if (zone.zoneId == 0) {
                state.totalCells = zone.lastIndex - zone.firstIndex + 1;
            } else if (zone.zoneType != 0) {
                state.totalCells = zone.lastIndex - zone.firstIndex + 1;
                if (zone.elementType == 0 && sec.children.size() >= 2) {
                    for (const auto& v : sec.children[1].values) {
                        zone.perCellTypes.push_back(parseInt(v));
                    }
                }
                state.cellZones.push_back(std::move(zone));
            }
            break;
        }
        case 13: {  // faces
            if (sec.children.size() < 2) break;
            const auto& header = sec.children[0].values;
            if (header.size() < 5) break;
            int zoneId = static_cast<int>(parseHex(header[0]));
            std::size_t firstFaceIndex = parseHex(header[1]);
            std::size_t lastFaceIndex = parseHex(header[2]);
            int type = static_cast<int>(parseHex(header[3]));
            int elemType = static_cast<int>(parseHex(header[4]));

            state.faceZoneTypes[zoneId] = type;

            std::size_t nFaces = lastFaceIndex - firstFaceIndex + 1;

            if (elemType == 0) {
                const auto& data = sec.children[1].values;
                // Mixed face zone: each face carries its own node count.
                std::size_t offset = 0;
                for (std::size_t i = 0; i < nFaces; ++i) {
                    if (offset >= data.size()) break;
                    int npf = parseInt(data[offset++]);
                    if (npf < 2) npf = 2;

                    FaceRecord face;
                    face.zoneId = zoneId;
                    bool ok = true;
                    for (int n = 0; n < npf; ++n) {
                        if (offset >= data.size()) { ok = false; break; }
                        std::size_t vi = parseHex(data[offset++]);
                        if (vi == 0) { ok = false; break; }
                        face.vertices.push_back(vi - 1);
                    }
                    if (!ok || offset + 2 > data.size()) break;
                    face.rightCell = static_cast<int>(parseHex(data[offset++])) - 1;
                    face.leftCell = static_cast<int>(parseHex(data[offset++])) - 1;
                    if (!face.vertices.empty()) state.faces.push_back(std::move(face));
                }
            } else {
                int nodesPerFace = 2;
                switch (elemType) {
                    case 2: nodesPerFace = 2; break;
                    case 3: nodesPerFace = 3; break;
                    case 4: nodesPerFace = 4; break;
                    default: nodesPerFace = 2; break;
                }
                if (Dim == 2) nodesPerFace = 2;

                const auto& data = sec.children[1].values;
                std::size_t valuesPerFace = static_cast<std::size_t>(nodesPerFace) + 2;
                std::size_t expected = nFaces * valuesPerFace;
                if (data.size() < expected) {
                    throw std::runtime_error(
                        "ANSYSMeshReader: face zone " + std::to_string(zoneId) +
                        " expected " + std::to_string(expected) +
                        " values, got " + std::to_string(data.size()));
                }

                for (std::size_t i = 0; i < nFaces; ++i) {
                    FaceRecord face;
                    face.zoneId = zoneId;
                    for (int n = 0; n < nodesPerFace; ++n) {
                        std::size_t vi = parseHex(data[i * valuesPerFace + n]);
                        if (vi == 0) { face.vertices.clear(); break; }
                        face.vertices.push_back(vi - 1);
                    }
                    if (face.vertices.empty()) continue;
                    face.rightCell = static_cast<int>(parseHex(data[i * valuesPerFace + nodesPerFace])) - 1;
                    face.leftCell = static_cast<int>(parseHex(data[i * valuesPerFace + nodesPerFace + 1])) - 1;
                    state.faces.push_back(std::move(face));
                }
            }
            break;
        }
        case 39:  // element group (legacy zone)
        case 45: {  // zone name/type
            if (sec.children.empty()) break;
            const auto& header = sec.children[0].values;
            if (header.size() < 3) break;
            int zoneId = parseInt(header[0]);
            state.zoneTypes[zoneId] = header[1];
            state.zoneNames[zoneId] = header[2];
            break;
        }
        default:
            break;
    }
}

// ============================================================================
// Cell Reconstruction
// ============================================================================

template<std::size_t Dim>
std::vector<std::vector<std::size_t>>
ANSYSMeshReader<Dim>::reconstructCells(
    const std::vector<FaceRecord>& faces,
    std::size_t cellCount,
    const std::vector<std::array<double, Dim>>& points) {

    std::vector<std::vector<std::size_t>> cellToFaces(cellCount);

    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        if (f.rightCell >= 0 && static_cast<std::size_t>(f.rightCell) < cellCount) {
            cellToFaces[f.rightCell].push_back(i);
        }
        if (f.leftCell >= 0 && static_cast<std::size_t>(f.leftCell) < cellCount) {
            cellToFaces[f.leftCell].push_back(i);
        }
    }

    std::vector<std::vector<std::size_t>> cells(cellCount);
    for (std::size_t c = 0; c < cellCount; ++c) {
        const auto& cf = cellToFaces[c];
        if (cf.empty()) continue;

        if (cf.size() == 1) {
            bool valid = !faces[cf[0]].vertices.empty();
            for (std::size_t v : faces[cf[0]].vertices) if (v >= points.size()) { valid = false; break; }
            if (valid) cells[c] = faces[cf[0]].vertices;
            else cells[c].clear();
            continue;
        }

        if constexpr (Dim == 3) {
            // In 3D a cell face is a polygon, not an edge, so the edge walk
            // below cannot reconstruct a vertex loop. The vertices are the
            // union of the cell's face vertices; that order is arbitrary, so
            // canonicalize it into the VTK corner order here. Everything
            // downstream (VTU export, isosurface tets, volume voxelization)
            // then sees a well-defined element layout.
            std::vector<std::size_t> verts;
            std::unordered_map<std::size_t, char> seen;
            for (std::size_t fi : cf) {
                for (std::size_t v : faces[fi].vertices) {
                    if (seen.emplace(v, 1).second) verts.push_back(v);
                }
            }

             std::vector<std::vector<std::size_t>> loops;
             loops.reserve(cf.size());
             for (std::size_t fi : cf) loops.push_back(faces[fi].vertices);
             cell_topology::canonicalize(verts, loops, points);

             bool valid = !verts.empty();
             for (std::size_t v : verts) if (v >= points.size()) { valid = false; break; }
             if (valid) cells[c] = std::move(verts);
             else cells[c].clear();
             continue;
        }

        std::unordered_map<std::size_t, std::vector<std::size_t>> vertToFaces;
        for (std::size_t fi : cf) {
            for (std::size_t v : faces[fi].vertices) {
                vertToFaces[v].push_back(fi);
            }
        }

        std::vector<std::size_t> orderedVerts;
        std::vector<char> used(cf.size(), false);

         std::size_t firstFaceIdx = cf[0];
         const FaceRecord& firstFace = faces[firstFaceIdx];
         if (firstFace.vertices.size() < 2) continue;
         std::size_t startVert = firstFace.vertices[0];
        std::size_t currentVert = firstFace.vertices[1];
        orderedVerts.push_back(startVert);
        orderedVerts.push_back(currentVert);
        used[0] = true;

        int iterations = 0;
        int maxIterations = static_cast<int>(cf.size()) * 4;
        while (currentVert != startVert && iterations < maxIterations) {
            bool found = false;
            for (std::size_t i = 0; i < cf.size(); ++i) {
                if (used[i]) continue;
                const FaceRecord& f = faces[cf[i]];
                if (f.vertices[0] == currentVert) {
                    currentVert = f.vertices[1];
                    used[i] = true;
                    found = true;
                    if (currentVert != startVert) orderedVerts.push_back(currentVert);
                    break;
                } else if (f.vertices[1] == currentVert) {
                    currentVert = f.vertices[0];
                    used[i] = true;
                    found = true;
                    if (currentVert != startVert) orderedVerts.push_back(currentVert);
                    break;
                }
            }
            if (!found) break;
            iterations++;
        }

         if (orderedVerts.size() >= 3 && orderedVerts.back() == orderedVerts.front()) {
             orderedVerts.pop_back();
         }

         bool valid = !orderedVerts.empty();
         for (std::size_t v : orderedVerts) if (v >= points.size()) { valid = false; break; }
         if (valid) cells[c] = std::move(orderedVerts);
    }

    return cells;
}

// ============================================================================
// Cell Face Topology
// ============================================================================

template<std::size_t Dim>
void ANSYSMeshReader<Dim>::appendCellFacesFlat(
    const std::vector<FaceRecord>& faces,
    std::size_t cellCount,
    const std::vector<std::vector<std::size_t>>& cellVertices,
    FlatCellFaces& outCellFaces) {

    // Same cell -> face-record grouping as the old nested reconstructor:
    // each face appends to its right cell first, then its left cell, so the
    // per-cell loop order (ascending face record, right-before-left on a
    // degenerate face) is unchanged.
    std::vector<std::vector<std::size_t>> cellToFaces(cellCount);
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        if (f.rightCell >= 0 && static_cast<std::size_t>(f.rightCell) < cellCount) {
            cellToFaces[f.rightCell].push_back(i);
        }
        if (f.leftCell >= 0 && static_cast<std::size_t>(f.leftCell) < cellCount) {
            cellToFaces[f.leftCell].push_back(i);
        }
    }

    outCellFaces.start(cellCount);
    for (std::size_t c = 0; c < cellCount; ++c) {
        // Match read()'s compaction: reconstructed-empty cells produce no
        // Mesh cell and therefore no occurrence range.
        if (c < cellVertices.size() && cellVertices[c].empty()) continue;
        for (std::size_t fi : cellToFaces[c]) {
            outCellFaces.appendLoop(faces[fi].vertices);
        }
        outCellFaces.finishCell();
    }
}

// ============================================================================
// Boundary Group Extraction
// ============================================================================

template<std::size_t Dim>
std::map<std::string, std::vector<std::size_t>>
ANSYSMeshReader<Dim>::extractBoundaryGroups(
    const Mesh<Dim>& mesh,
    const std::vector<FaceRecord>& faces,
    const std::map<int, std::string>& zoneNames,
    const std::map<int, std::string>& zoneTypes,
    const std::map<int, int>& faceZoneTypes) {

    std::size_t nFaces = mesh.nFaces();
    std::map<std::vector<std::size_t>, std::size_t> faceVertexToIdx;
    for (std::size_t fi = 0; fi < nFaces; ++fi) {
        const auto fvRow = mesh.faceVertices(fi);
        std::vector<std::size_t> verts(fvRow.begin(), fvRow.end());
        std::sort(verts.begin(), verts.end());
        faceVertexToIdx[verts] = fi;
    }

    std::map<std::string, std::vector<std::size_t>> boundaryGroups;

    auto collectZoneFaces = [&](int zoneId, const std::vector<FaceRecord>& faces,
                                 const std::map<std::vector<std::size_t>, std::size_t>& faceMap) {
        std::vector<std::size_t> indices;
        for (const auto& face : faces) {
            if (face.zoneId != zoneId) continue;
            if (face.rightCell >= 0 && face.leftCell >= 0) continue;

            std::vector<std::size_t> fv = face.vertices;
            std::sort(fv.begin(), fv.end());
            auto it = faceMap.find(fv);
            if (it != faceMap.end()) {
                indices.push_back(it->second);
            }
        }
        return indices;
    };

    for (const auto& [zoneId, zoneName] : zoneNames) {
        auto indices = collectZoneFaces(zoneId, faces, faceVertexToIdx);
        if (!indices.empty()) {
            boundaryGroups[zoneName] = std::move(indices);
        }
    }

    std::set<int> namedZones;
    for (const auto& [zoneId, zoneName] : zoneNames) {
        namedZones.insert(zoneId);
    }

    for (const auto& [zoneId, zoneType] : faceZoneTypes) {
        if (namedZones.count(zoneId)) continue;

        bool hasBoundaryFaces = false;
        for (const auto& face : faces) {
            if (face.zoneId != zoneId) continue;
            if (face.rightCell < 0 || face.leftCell < 0) {
                hasBoundaryFaces = true;
                break;
            }
        }
        if (!hasBoundaryFaces) continue;

        auto indices = collectZoneFaces(zoneId, faces, faceVertexToIdx);
        if (!indices.empty()) {
            boundaryGroups["boundary_" + std::to_string(zoneId)] = std::move(indices);
        }
    }

    return boundaryGroups;
}

// ============================================================================
// Main Read Function
// ============================================================================

template<std::size_t Dim>
int ANSYSMeshReader<Dim>::detectDimension(const std::string& filename) {
    std::ifstream in(filename, std::ios::binary);
    if (!in) {
        throw std::runtime_error("ANSYSMeshReader: cannot open file '" + filename + "'");
    }

    // The mesh format starts with small top-level sections (comment, header,
    // dimension) before the bulk data, so stopping at section 2 costs nothing.
    Tokenizer tokenizer(in);
    while (true) {
        auto t = tokenizer.peek();
        if (t.kind == Token::End) break;
        if (t.kind == Token::LParen) {
            Section sec = parseNode(tokenizer);
            if (sec.code == 2) {
                if (sec.values.empty()) {
                    throw std::runtime_error(
                        "ANSYSMeshReader: empty dimension section in '" + filename + "'");
                }
                const int dim = parseInt(sec.values[0]);
                if (dim != 2 && dim != 3) {
                    throw std::runtime_error(
                        "ANSYSMeshReader: unsupported mesh dimension " + std::to_string(dim));
                }
                return dim;
            }
        } else {
            tokenizer.next();
        }
    }

    throw std::runtime_error(
        "ANSYSMeshReader: no dimension section found in '" + filename + "'");
}

template<std::size_t Dim>
typename ANSYSMeshReader<Dim>::Result
ANSYSMeshReader<Dim>::read(const std::string& filename) {
    std::ifstream in(filename, std::ios::binary);
    if (!in) {
        throw std::runtime_error("ANSYSMeshReader: cannot open file '" + filename + "'");
    }

    Tokenizer tokenizer(in);
    ParseState state;

    while (true) {
        auto t = tokenizer.peek();
        if (t.kind == Token::End) break;
        if (t.kind == Token::LParen) {
            Section sec = parseNode(tokenizer);
            handleSection(sec, state);
        } else {
            tokenizer.next();
        }
    }

    if (state.vertices.empty()) {
        throw std::runtime_error("ANSYSMeshReader: no vertices found in '" + filename + "'");
    }
    if (state.faces.empty()) {
        throw std::runtime_error("ANSYSMeshReader: no faces found in '" + filename + "'");
    }
    if (state.totalCells == 0) {
        throw std::runtime_error("ANSYSMeshReader: no cells found in '" + filename + "'");
    }

    auto cellVerts = reconstructCells(state.faces, state.totalCells, state.vertices);

    // Compact the reconstructed cells into the flat cell-node CSR with the
    // same keep predicate the old meshCells loop used (empty reconstructed
    // cells are dropped). appendCellFacesFlat compacts the occurrence CSR with
    // the identical predicate, so cell rows stay aligned.
    std::vector<std::uint32_t> cellNodeOff{0};
    std::vector<std::uint32_t> cellNodeVerts;
    cellNodeOff.reserve(cellVerts.size() + 1);
    for (const auto& cv : cellVerts) {
        if (cv.empty()) continue;
        for (std::size_t v : cv)
            cellNodeVerts.push_back(static_cast<std::uint32_t>(v));
        cellNodeOff.push_back(static_cast<std::uint32_t>(cellNodeVerts.size()));
    }

    if (cellNodeOff.size() <= 1) {
        throw std::runtime_error("ANSYSMeshReader: cell reconstruction produced no valid cells");
    }

    FlatCellFaces cellFaceFlat;
    appendCellFacesFlat(state.faces, state.totalCells, cellVerts, cellFaceFlat);

    // The explicit face topology keeps the element node order irrelevant: the
    // mesh builds its faces from the face records instead of assuming a VTK
    // element layout that this format does not use.
    Mesh<Dim> mesh = Mesh<Dim>::fromFlat(
        state.vertices, std::move(cellNodeOff),
        std::move(cellNodeVerts), std::move(cellFaceFlat));

    auto boundaryGroups = extractBoundaryGroups(
        mesh, state.faces, state.zoneNames, state.zoneTypes, state.faceZoneTypes);

    mesh.setBoundaryGroups(boundaryGroups);

    Result result;
    result.mesh = std::move(mesh);
    result.boundaryGroups = std::move(boundaryGroups);
    return result;
}

// ============================================================================
// Template Instantiation
// ============================================================================

template class ANSYSMeshReader<2>;
template class ANSYSMeshReader<3>;

} // namespace fvm
