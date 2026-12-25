// What a picture costs: the same picture again and again, each seen from a little further round, one after the other so that none waits for the one before it.
#pragma once
#include "renderer.hpp"

#include <nlohmann/json.hpp>

#include <functional>

namespace catalog {

// draw(i) makes picture number i. clocked: it starts the clock of the renderer itself, as Renderer::draw() does. Times in milliseconds: "middle" of all, and "low", the tenth part that was the fastest: what the
// card needs when nobody else is at work on it.
nlohmann::json bench(Renderer& renderer, int pictures, bool clocked, const std::function<void(int)>& draw);

}  // namespace catalog
