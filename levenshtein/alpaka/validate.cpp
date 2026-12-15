#include "backend.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" distances_result_t* distances(char**, int) noexcept;
using List = std::vector<std::string>;

long reference(std::string const& x, std::string const& y) {
    std::vector<long> row(y.size()+1);
    std::iota(row.begin(), row.end(), 0L);
    for (char c : x) {
        long corner = row.front();
        ++row.front();
        for (std::size_t k=1; k<row.size(); ++k) {
            auto old = row[k];
            row[k] = std::min({old+1, row[k-1]+1, corner+(c!=y[k-1])});
            corner = old;
        }
    }
    return row.back();
}

void verify(List words) {
    std::vector<char*> input;
    for (auto& s : words) input.push_back(s.data());
    auto* r = distances(input.data(), static_cast<int>(input.size()));
    auto n = words.size();
    if (!r || r->count != int(n*(n-1)/2)) throw std::runtime_error("invalid result size");
    long sum = 0;
    int pos = 0;
    for (std::size_t i=0; i<n; ++i)
        for (std::size_t j=i+1; j<n; ++j) {
            auto expected = reference(words[i],words[j]);
            if (r->distances[pos++] != expected)
                throw std::runtime_error("incorrect pair " + std::to_string(i) + ", " + std::to_string(j));
            sum += expected;
        }
    std::cout << n << " words, " << pos << " pairs passed, sum " << sum << '\n';
    std::free(r->distances);
    std::free(r);
}

int runValidation(int argc, char** argv) {
    verify({});
    verify({"a"});
    verify({"", "", ""});
    for (int length : {65534,65535,65536})
        verify({"a", "", "abc", std::string(length, 'a')});
    verify({"", "aa", "a", "", "ab", "kitten", "sitting", "ab", "\xff\x80", "\xff\xff"});
    std::mt19937 rng(5421);
    auto generate = [&](int length, int alphabet) {
        std::string word(length, ' ');
        for (auto& c : word) c = static_cast<char>(1+rng()%alphabet);
        return word;
    };
    List mix;
    for (int length : {31,32,33,63,64,65,127,128,129,320,321,384,385,704,705,768,769,1023,1024,1025,1301})
        mix.push_back(generate(length,255));
    mix.push_back(mix.back());
    std::shuffle(mix.begin(),mix.end(),rng);
    verify(mix);
    for (int n : {3,5,9}) {
        List group;
        for (int i=0; i<n; ++i) group.push_back(generate(750,26));
        verify(group);
    }
    for (int n : {3,5,9}) {
        List cases;
        for (int length : {705,750,768}) {
            cases.assign(n,generate(length,26));
            for (int i=1; i<n; ++i) cases[i][rng()%length]='X';
            verify(cases);
            for (int i=1; i<n; ++i)
                std::rotate(cases[i].begin(),cases[i].begin()+i*58,cases[i].end());
            verify(cases);
        }
    }
    List many;
    for (int i=0; i<160; ++i) many.push_back(generate(rng()%101,3));
    verify(many);
    if (argc==2) {
        std::ifstream file(argv[1]);
        List words;
        for (std::string line; std::getline(file,line);)
            if (!line.empty()) words.push_back(line);
        if (!file.eof() || words.empty()) return 1;
        verify(words);
        for (auto& s : words) s = generate(s.size(),26);
        verify(words);
    }
    return 0;
}

int main(int argc, char** argv) {
    lev::initialize(argv[0]);
    if (!lev::loadError().empty()) {
        std::cerr << lev::loadError() << '\n';
        return 1;
    }
    bool tested = false;
    for (auto const& name : lev::backendNames()) {
        if (!lev::backendAvailable(name)) {
            std::cout << "Skipping unavailable backend " << name << '\n';
            continue;
        }
        if (!lev::selectBackend(name)) {
            std::cerr << "Cannot select backend " << name << '\n';
            return 1;
        }
        std::cout << "Testing backend " << name << '\n';
        if (runValidation(argc, argv) != 0) return 1;
        tested = true;
    }
    if (!tested) {
        std::cerr << "No Alpaka backend available\n";
        return 1;
    }
    return 0;
}
