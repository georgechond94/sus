// The user's own taste (ADR 0027).
#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "generator/composer.hpp"
#include "generator/taste.hpp"

using namespace chordgen;
using gen::Taste;
using gen::TasteRating;
using gen::TasteVec;

namespace {

Chord ch(int degree, Quality q) {
  return Chord::make(degree, q);
}

// I vi IV V: bright; i iv v i-ish minor: dark; a jazzy ii-V-I with sevenths.
std::vector<Chord> bright() {
  return {ch(0, Quality::Maj), ch(9, Quality::Min), ch(5, Quality::Maj), ch(7, Quality::Maj)};
}
std::vector<Chord> dark() {
  return {ch(9, Quality::Min), ch(2, Quality::Min), ch(4, Quality::Min), ch(9, Quality::Min)};
}
std::vector<Chord> jazzy() {
  return {ch(2, Quality::Min7), ch(7, Quality::Dom7), ch(0, Quality::Maj7), ch(9, Quality::Min7)};
}

constexpr std::size_t kMinorShare = 7;

std::vector<double> ref_of(std::initializer_list<std::vector<Chord>> pool) {
  const std::vector<std::vector<Chord>> v(pool);
  const auto m = gen::mean_features(v, Mode::Major);
  return {m.begin(), m.end()};
}

std::unique_ptr<gen::Composer> tiny() {
  return gen::Composer::load(std::string(CHORDGEN_GOLDEN_DIR) + "/tiny_export");
}

double minor_share(const std::vector<Chord>& p) {
  return gen::taste_features(p, Mode::Major)[kMinorShare];
}

}  // namespace

TEST_CASE("taste features are shares of chords and moves, relative to the key", "[taste]") {
  const auto f = gen::taste_features(bright(), Mode::Major);
  double chords = 0, moves = 0;
  for (int i = 0; i < 84; ++i) {
    chords += f[static_cast<std::size_t>(gen::kTasteDense + i)];
    moves += f[static_cast<std::size_t>(gen::kTasteDense + 84 + i)];
  }
  CHECK(chords == Catch::Approx(1.0));
  CHECK(moves == Catch::Approx(1.0));
  CHECK(f[kMinorShare] == Catch::Approx(0.25));                                     // Am
  CHECK(f[gen::kTasteDense + 9 * gen::kTasteFamilies + 1] == Catch::Approx(0.25));  // vi minor
  // C -> Am is a root move of 9 to a minor chord.
  CHECK(f[gen::kTasteDense + 84 + 9 * gen::kTasteFamilies + 1] == Catch::Approx(1.0 / 3));
  CHECK(gen::taste_features(jazzy(), Mode::Major)[4] == Catch::Approx(1.0));  // all sevenths
  CHECK(gen::taste_features(dark(), Mode::Major)[kMinorShare] == Catch::Approx(1.0));
  for (const double v : f) {
    CHECK(v >= 0.0);
    CHECK(v <= 1.0);
  }
}

TEST_CASE("no ratings: no taste, and nothing changes", "[taste]") {
  const auto t = Taste::fit({});
  CHECK_FALSE(t.active());
  CHECK(t.confidence() == 0.0);
  const std::vector<TasteVec> pool = {gen::taste_features(bright(), Mode::Major),
                                      gen::taste_features(dark(), Mode::Major)};
  for (const double v : t.terms(pool)) CHECK(v == 0.0);
}

TEST_CASE("likes pull toward what the liked ones have more of; nahs push away", "[taste]") {
  const auto ref = ref_of({bright(), dark(), jazzy()});
  const std::vector<TasteVec> pool = {gen::taste_features(bright(), Mode::Major),
                                      gen::taste_features(dark(), Mode::Major),
                                      gen::taste_features(jazzy(), Mode::Major)};
  std::vector<TasteRating> likes;
  for (int i = 0; i < 10; ++i) likes.push_back({dark(), Mode::Major, 1, ref});
  const auto t = Taste::fit(likes);
  CHECK(t.weights()[kMinorShare] > 0);
  auto terms = t.terms(pool);
  CHECK(terms[1] > terms[0]);
  CHECK(terms[1] > terms[2]);
  for (const double v : terms) CHECK(std::abs(v) <= Taste::kWeight);
  std::vector<TasteRating> nahs;
  for (int i = 0; i < 10; ++i) nahs.push_back({dark(), Mode::Major, -1, ref});
  const auto n = Taste::fit(nahs);
  CHECK(n.weights()[kMinorShare] < 0);
  terms = n.terms(pool);
  CHECK(terms[1] < terms[0]);
  CHECK(terms[1] < terms[2]);
}

TEST_CASE("a Keep counts double; order does not matter; more ratings, more pull", "[taste]") {
  const auto ref = ref_of({bright(), dark(), jazzy()});
  const auto keep = Taste::fit(std::vector<TasteRating>{{dark(), Mode::Major, 2, ref}});
  const auto two = Taste::fit(
      std::vector<TasteRating>{{dark(), Mode::Major, 1, ref}, {dark(), Mode::Major, 1, ref}});
  CHECK(keep.weights()[kMinorShare] == Catch::Approx(two.weights()[kMinorShare]));
  CHECK(keep.confidence() == Catch::Approx(two.confidence()));
  std::vector<TasteRating> mixed = {{dark(), Mode::Major, 1, ref},
                                    {bright(), Mode::Major, -1, ref},
                                    {jazzy(), Mode::Major, 2, ref}};
  const auto a = Taste::fit(mixed);
  std::reverse(mixed.begin(), mixed.end());
  const auto b = Taste::fit(mixed);
  for (std::size_t i = 0; i < a.weights().size(); ++i)
    CHECK(a.weights()[i] == Catch::Approx(b.weights()[i]));
  // Gradual: the pull grows with consistent ratings, and one rating moves little.
  const std::vector<TasteVec> pool = {gen::taste_features(bright(), Mode::Major),
                                      gen::taste_features(dark(), Mode::Major)};
  double last = 0;
  for (const int k : {1, 3, 10, 30, 100}) {
    std::vector<TasteRating> rs(static_cast<std::size_t>(k), {dark(), Mode::Major, 1, ref});
    const auto t = Taste::fit(rs);
    const auto terms = t.terms(pool);
    const double pull = terms[1] - terms[0];
    INFO(k << " likes: pull " << pull);
    CHECK(pull > last);
    last = pull;
    if (k == 1) CHECK(pull < 0.25 * Taste::kWeight);  // one like barely moves it
    if (k == 3) CHECK(pull < 0.6 * Taste::kWeight);
  }
  CHECK(last > 1.5 * Taste::kWeight);
}

TEST_CASE("liked relative to the options they were chosen from", "[taste]") {
  // Liking a dark progression picked from dark options says nothing about darkness.
  const auto dark_pool = ref_of({dark(), dark(), dark()});
  std::vector<TasteRating> rs(10, {dark(), Mode::Major, 1, dark_pool});
  CHECK(Taste::fit(rs).weights()[kMinorShare] == Catch::Approx(0.0).margin(1e-12));
  // With no reference, it is measured against everything rated.
  std::vector<TasteRating> norefs = {{dark(), Mode::Major, 1, {}}, {bright(), Mode::Major, -1, {}}};
  CHECK(Taste::fit(norefs).weights()[kMinorShare] > 0);
}

TEST_CASE("composer: no taste and an empty taste give the same progressions", "[taste]") {
  auto a = tiny();
  auto b = tiny();
  const Taste empty;
  for (std::uint64_t seed = 1; seed <= 6; ++seed) {
    gen::Request r;
    r.length = 4;
    r.seed = seed;
    r.complexity = 3.0;
    const auto x = a->compose(r);
    r.taste = &empty;
    const auto y = b->compose(r);
    CHECK(x.best.chords == y.best.chords);
    REQUIRE(x.alternatives.size() == y.alternatives.size());
    for (std::size_t i = 0; i < x.alternatives.size(); ++i)
      CHECK(x.alternatives[i].chords == y.alternatives[i].chords);
    CHECK(x.taste_reference.size() == static_cast<std::size_t>(gen::kTasteFeatures));
  }
}

TEST_CASE("composer: a taste for minor chords picks more of them", "[taste]") {
  auto base = tiny();
  auto tasted = tiny();
  // The user liked the most minor option and disliked the least, 20 times over.
  std::vector<TasteRating> rs;
  for (std::uint64_t seed = 100; seed < 120; ++seed) {
    gen::Request r;
    r.length = 4;
    r.seed = seed;
    r.complexity = 3.0;
    auto c = tiny();
    const auto res = c->compose(r);
    std::vector<std::vector<Chord>> opts = {res.best.chords};
    for (const auto& alt : res.alternatives) opts.push_back(alt.chords);
    const auto most = *std::max_element(
        opts.begin(), opts.end(), [](auto& x, auto& y) { return minor_share(x) < minor_share(y); });
    const auto least = *std::min_element(
        opts.begin(), opts.end(), [](auto& x, auto& y) { return minor_share(x) < minor_share(y); });
    rs.push_back({most, Mode::Major, 1, res.taste_reference});
    rs.push_back({least, Mode::Major, -1, res.taste_reference});
  }
  const auto taste = Taste::fit(rs);
  REQUIRE(taste.weights()[kMinorShare] > 0);
  double without = 0, with = 0;
  for (std::uint64_t seed = 1; seed <= 30; ++seed) {
    gen::Request r;
    r.length = 4;
    r.seed = seed;
    r.complexity = 3.0;
    without += minor_share(base->compose(r).best.chords);
    r.taste = &taste;
    with += minor_share(tasted->compose(r).best.chords);
  }
  INFO("minor share of the picks: " << without / 30 << " -> " << with / 30);
  CHECK(with > without + 0.05 * 30);
}
