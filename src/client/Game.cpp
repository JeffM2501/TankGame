#include "client/Game.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "game/Protocol.h"
#include "net/Net.h"

#include <SDL3/SDL.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <format>

namespace tg::client {

namespace {

constexpr float kMouseSensitivity = 0.0025f; // radians per pixel
constexpr float kMinPitch = glm::radians(-10.0f);
constexpr float kMaxPitch = glm::radians(30.0f);
constexpr float kFovY = glm::radians(70.0f);
constexpr double kConnectTimeoutSeconds = 5.0;

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

float lerpAngle(float a, float b, float t)
{
    return a + wrapAngle(b - a) * t;
}

glm::vec4 materialColor(const std::string& material)
{
    if (material == "wall")
        return {0.58f, 0.58f, 0.62f, 1.0f};
    if (material == "target")
        return {0.80f, 0.24f, 0.18f, 1.0f};
    return {0.66f, 0.55f, 0.40f, 1.0f};
}

// Team tints applied to tank models (team 0 keeps the model's own colours).
glm::vec4 teamTint(int team)
{
    switch (team) {
    case 1:
        return {0.75f, 0.85f, 1.35f, 1.0f};
    case 2:
        return {1.35f, 0.8f, 0.75f, 1.0f};
    case 3:
        return {1.3f, 1.2f, 0.7f, 1.0f};
    default:
        return {1.0f, 1.0f, 1.0f, 1.0f};
    }
}

glm::mat4 boxMatrix(const sim::CollisionBox& box)
{
    glm::mat4 m = glm::translate(glm::mat4(1.0f), box.center());
    m = glm::rotate(m, box.yaw, glm::vec3(0, 1, 0));
    return glm::scale(m, box.half * 2.0f);
}

template <class T>
const T* findById(const std::vector<T>& items, std::uint32_t id)
{
    for (const T& item : items)
        if (item.id == id)
            return &item;
    return nullptr;
}

} // namespace

Game::Game() = default;
Game::~Game()
{
    if (m_transport)
        m_transport->disconnect();
}

bool Game::loadMap(const std::string& name, std::optional<sim::Map>& map, std::filesystem::path* path,
                   std::string* error)
{
    std::filesystem::path mapPath = name;
    if (!mapPath.has_extension())
        mapPath = m_dataDir / "maps" / (name + ".json");
    map = sim::loadMapFile(mapPath, error);
    if (path)
        *path = mapPath;
    return map.has_value();
}

bool Game::init(SDL_Window* window, const GameOptions& options, std::string* error)
{
    m_window = window;
    m_options = options;

    const auto dataDir = findDataDir();
    if (!dataDir) {
        *error = "data/ directory not found (set TANKGAME_DATA)";
        return false;
    }
    m_dataDir = *dataDir;
    auto defs = sim::loadDefs(m_dataDir, error);
    if (!defs)
        return false;
    m_defs = std::move(*defs);

    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.init(window, shaderDir, error))
        return false;
    m_cube = m_renderer.createMesh(render::makeCube());
    for (const auto& [id, chassis] : m_defs.chassis) {
        auto model = render::loadModel(m_renderer, m_dataDir / chassis.model, error);
        if (!model)
            return false;
        TankVisual visual{std::move(*model)};
        visual.turretNode = visual.model.findNode("turret");
        visual.barrelNode = visual.model.findNode("barrel");
        m_tankVisuals.emplace(id, std::move(visual));
    }

    if (!options.connectHost.empty()) {
        if (!connect(error))
            return false;
    } else {
        std::optional<sim::Map> map;
        if (!loadMap(options.map, map, nullptr, error))
            return false;
        m_world = std::make_unique<sim::World>(m_defs, *map);
        m_offlineTankId = m_world->addTank(options.chassis, options.weapon);
        if (m_offlineTankId == 0) {
            *error = "unknown chassis '" + options.chassis + "' or weapon '" + options.weapon + "'";
            return false;
        }
        m_prevTanks = m_world->tanks();
        m_prevProjectiles = m_world->projectiles();
    }

    const sim::Map& map = world().map();
    m_ground = m_renderer.createMesh(render::makeGroundPlane(std::max(map.size.x, map.size.y) * 2.0f));
    m_targetFlash.assign(world().targets().size(), 0.0f);
    TG_INFO("map '{}' by {}: {} solids, {} targets", map.name, map.author, world().solids().size(),
            world().targets().size());
    TG_INFO("controls: WASD drive, mouse aim, left click fire, space jump (debug), Esc release mouse");

    // Autopilot leaves the mouse alone so it can run while you use other windows.
    if (!options.autopilot)
        setMouseCaptured(true);
    return true;
}

bool Game::connect(std::string* error)
{
    m_transport = std::make_unique<net::EnetClientTransport>();
    if (m_options.link.enabled()) {
        m_transport->setLinkSimulation(m_options.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", m_options.link.latencyMs,
                m_options.link.jitterMs, m_options.link.lossPercent);
    }
    const std::uint16_t port = m_options.port ? m_options.port : net::kDefaultPort;
    if (!m_transport->connect(m_options.connectHost, port)) {
        *error = "cannot connect to " + m_options.connectHost;
        return false;
    }
    TG_INFO("connecting to {}:{}", m_options.connectHost, port);

    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
    hello.playerName = m_options.playerName;
    hello.chassis = m_options.chassis;
    hello.weapon = m_options.weapon;
    m_session = std::make_unique<game::ClientSession>(m_defs, hello);

    // Wait for the handshake (keeping the window responsive).
    const double deadline = monotonicSeconds() + kConnectTimeoutSeconds;
    while (m_session->state() == game::ClientSession::State::Connecting) {
        if (monotonicSeconds() > deadline) {
            *error = "timed out connecting to " + m_options.connectHost;
            return false;
        }
        SDL_PumpEvents();
        m_netEvents.clear();
        m_transport->poll(m_netEvents, 10);
        for (const auto& ev : m_netEvents) {
            if (ev.type == net::TransportEvent::Type::Connected)
                m_transport->send(m_session->helloPacket(), true);
            else if (ev.type == net::TransportEvent::Type::Disconnected && !m_session->rejectReason().empty())
                break;
            else if (ev.type == net::TransportEvent::Type::Disconnected) {
                *error = "server closed the connection";
                return false;
            } else
                m_session->onPacket(ev.bytes);
        }
    }
    if (m_session->state() == game::ClientSession::State::Rejected) {
        *error = "server rejected us: " + m_session->rejectReason();
        return false;
    }

    // The server tells us the map; our copy of the data must match its exactly.
    const net::Welcome& welcome = m_session->welcome();
    std::optional<sim::Map> map;
    std::filesystem::path mapPath;
    if (!loadMap(welcome.mapName, map, &mapPath, error))
        return false;
    const auto hash = game::hashGameContent(m_dataDir, mapPath);
    if (!hash || *hash != welcome.contentHash) {
        *error = "game data differs from the server's (map '" + welcome.mapName + "')";
        return false;
    }
    m_session->start(*map);
    m_clock = FixedTimestep(static_cast<double>(welcome.tickRate));
    TG_INFO("joined as client {}, tank {}", welcome.clientId, welcome.tankId);
    return true;
}

const sim::World& Game::world() const
{
    return m_session ? *m_session->world() : *m_world;
}

std::uint32_t Game::localTankId() const
{
    return m_session ? m_session->localTankId() : m_offlineTankId;
}

void Game::setMouseCaptured(bool captured)
{
    m_mouseCaptured = captured;
    SDL_SetWindowRelativeMouseMode(m_window, captured);
}

void Game::handleEvent(const SDL_Event& event)
{
    switch (event.type) {
    case SDL_EVENT_QUIT:
        m_quit = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_ESCAPE)
            setMouseCaptured(false);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!m_mouseCaptured && !m_options.autopilot)
            setMouseCaptured(true);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (m_mouseCaptured)
            setMouseCaptured(false);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_mouseCaptured) {
            m_aimYaw = wrapAngle(m_aimYaw - event.motion.xrel * kMouseSensitivity);
            m_aimPitch = std::clamp(m_aimPitch - event.motion.yrel * kMouseSensitivity, kMinPitch, kMaxPitch);
        }
        break;
    default:
        break;
    }
}

sim::TankInput Game::sampleInput()
{
    sim::TankInput input;
    input.aimYaw = m_aimYaw;
    input.aimPitch = m_aimPitch;

    if (m_options.autopilot) {
        input.forward = 0.6f;
        input.turn = 0.25f;
        m_aimYaw = wrapAngle(m_aimYaw + 0.004f);
        input.fire = true;
        return input;
    }
    if (!m_mouseCaptured)
        return input;

    const bool* keys = SDL_GetKeyboardState(nullptr);
    input.forward = (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP] ? 1.0f : 0.0f) -
                    (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f);
    input.turn = (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f) -
                 (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f);
    input.jump = keys[SDL_SCANCODE_SPACE];
    input.fire = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
    return input;
}

void Game::consumeEvents(const std::vector<sim::SimEvent>& events)
{
    const std::uint32_t me = localTankId();
    for (const sim::SimEvent& e : events) {
        switch (e.type) {
        case sim::SimEvent::Type::ShotFired:
            m_effects.push_back({e.position, {1.0f, 0.85f, 0.4f, 1.0f}, 0.5f, 0.0f, 0.08f});
            break;
        case sim::SimEvent::Type::ProjectileHit:
            m_effects.push_back({e.position, {1.0f, 0.6f, 0.2f, 1.0f}, 1.2f, 0.0f, 0.25f});
            break;
        case sim::SimEvent::Type::TargetDamaged:
            if (e.index < m_targetFlash.size())
                m_targetFlash[e.index] = 0.12f;
            if (e.b == me)
                m_hitMarker = 0.15f;
            break;
        case sim::SimEvent::Type::TargetDestroyed:
            m_effects.push_back({e.position, {1.0f, 0.4f, 0.1f, 1.0f}, 4.0f, 0.0f, 0.5f});
            break;
        case sim::SimEvent::Type::TankDamaged:
            if (e.b == me)
                m_hitMarker = 0.15f;
            break;
        case sim::SimEvent::Type::TankDestroyed:
            m_effects.push_back({e.position, {1.0f, 0.4f, 0.1f, 1.0f}, 6.0f, 0.0f, 0.6f});
            if (e.b == me && e.a != me)
                TG_INFO("you destroyed tank {}", e.a);
            else if (e.a == me)
                TG_INFO("destroyed by tank {}", e.b);
            break;
        default:
            break;
        }
    }
}

void Game::stepOffline(double elapsedSeconds)
{
    const int ticks = m_clock.advance(elapsedSeconds);
    const float step = static_cast<float>(m_clock.stepSeconds());
    for (int i = 0; i < ticks; ++i) {
        m_prevTanks = m_world->tanks();
        m_prevProjectiles = m_world->projectiles();
        m_world->setInput(m_offlineTankId, sampleInput());
        m_world->step(step);
        consumeEvents(m_world->events());
    }
}

bool Game::stepOnline(double elapsedSeconds)
{
    m_netEvents.clear();
    m_transport->poll(m_netEvents);
    for (const auto& ev : m_netEvents) {
        if (ev.type == net::TransportEvent::Type::Disconnected) {
            TG_ERROR("lost connection to the server");
            return false;
        }
        if (ev.type == net::TransportEvent::Type::Packet)
            m_session->onPacket(ev.bytes);
    }

    const int ticks = m_clock.advance(elapsedSeconds);
    for (int i = 0; i < ticks; ++i)
        m_transport->send(m_session->tick(sampleInput()), false);
    m_session->advanceTime(elapsedSeconds);
    consumeEvents(m_session->takeEvents());
    return true;
}

game::ClientView Game::offlineView(float alpha) const
{
    game::ClientView view;
    for (const sim::Tank& tank : m_world->tanks()) {
        sim::Tank t = tank;
        if (const sim::Tank* prev = findById(m_prevTanks, tank.id)) {
            t.position = glm::mix(prev->position, tank.position, alpha);
            t.hullYaw = lerpAngle(prev->hullYaw, tank.hullYaw, alpha);
            t.aimYaw = lerpAngle(prev->aimYaw, tank.aimYaw, alpha);
            t.aimPitch = glm::mix(prev->aimPitch, tank.aimPitch, alpha);
        }
        view.tanks.push_back(t);
    }
    for (const sim::Projectile& p : m_world->projectiles()) {
        sim::Projectile q = p;
        if (const sim::Projectile* prev = findById(m_prevProjectiles, p.id))
            q.position = glm::mix(prev->position, p.position, alpha);
        view.projectiles.push_back(q);
    }
    return view;
}

bool Game::frame(double elapsedSeconds)
{
    const float dt = static_cast<float>(elapsedSeconds);
    if (m_session) {
        if (!stepOnline(elapsedSeconds))
            return false;
    } else {
        stepOffline(elapsedSeconds);
    }

    m_hitMarker = std::max(0.0f, m_hitMarker - dt);
    for (float& f : m_targetFlash)
        f = std::max(0.0f, f - dt);
    for (Effect& fx : m_effects)
        fx.age += dt;
    std::erase_if(m_effects, [](const Effect& fx) { return fx.age >= fx.duration; });

    const float alpha = static_cast<float>(m_clock.alpha());
    draw(m_session ? m_session->view(alpha) : offlineView(alpha));
    return m_renderer.render(m_lastViewProj, m_lastCameraPos);
}

std::string Game::statusText() const
{
    if (!m_session)
        return "offline";
    const game::ClientStats s = m_session->stats();
    return std::format("rtt {} ms, snapshots {} ok / {} dropped, correction {:.2f} m", m_transport->roundTripMs(),
                       s.snapshotsReceived, s.snapshotsDropped, s.lastCorrection);
}

void Game::draw(const game::ClientView& view)
{
    const std::uint32_t me = localTankId();
    const sim::Tank* found = findById(view.tanks, me);
    if (!found)
        return; // not spawned yet (waiting for the first snapshot)

    // The local tank uses the latest mouse aim for responsiveness.
    sim::Tank player = *found;
    if (!m_aimInitialized) {
        m_aimYaw = player.aimYaw;
        m_aimInitialized = true;
    }
    player.aimYaw = m_aimYaw;
    player.aimPitch = std::clamp(m_aimPitch, kMinPitch, kMaxPitch);

    const sim::World& w = world();

    // Third-person camera behind the turret, pulled in if a wall is in the way.
    const glm::vec3 pivot = player.turretPivot();
    const glm::vec3 camDir = sim::directionFromYawPitch(player.aimYaw, player.aimPitch * 0.6f - 0.2f);
    const glm::vec3 lift{0.0f, 1.2f, 0.0f};
    float camDistance = 4.0f + player.chassis->hitbox.z * 1.6f;
    camDistance = std::min(camDistance, w.raycast(pivot + lift, -camDir, camDistance, me) - 0.4f);
    glm::vec3 camPos = pivot + lift - camDir * std::max(camDistance, 1.0f);
    camPos.y = std::max(camPos.y, 0.4f);

    const glm::ivec2 px = m_renderer.pixelSize();
    const float aspect = px.y > 0 ? static_cast<float>(px.x) / static_cast<float>(px.y) : 16.0f / 9.0f;
    const glm::mat4 proj = glm::perspectiveRH_ZO(kFovY, aspect, 0.1f, 800.0f);
    const glm::mat4 viewMat = glm::lookAtRH(camPos, camPos + camDir, glm::vec3(0, 1, 0));
    m_lastViewProj = proj * viewMat;
    m_lastCameraPos = camPos;

    // Ground and map geometry (auto-repeating grid material).
    m_renderer.drawMesh(m_ground, glm::mat4(1.0f), {0.47f, 0.50f, 0.42f, 1.0f}, render::Material::Grid, 4.0f);
    for (const sim::SolidBox& s : w.solids())
        m_renderer.drawMesh(m_cube, boxMatrix(s.box), materialColor(s.material), render::Material::Grid,
                            s.material == "wall" ? 2.0f : 1.0f);
    const auto& targets = w.targets();
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const sim::Target& t = targets[i];
        if (!t.alive)
            continue;
        const float health = t.hitPoints / t.maxHitPoints;
        glm::vec4 color = materialColor("target") * glm::vec4(glm::vec3(0.5f + 0.5f * health), 1.0f);
        if (i < m_targetFlash.size() && m_targetFlash[i] > 0.0f)
            color = {1.0f, 1.0f, 1.0f, 1.0f};
        m_renderer.drawMesh(m_cube, boxMatrix(t.box), color, render::Material::Grid, 0.5f);
    }

    // Tanks.
    for (const sim::Tank& tank : view.tanks) {
        if (!tank.alive || !tank.chassis)
            continue;
        const sim::Tank& t = tank.id == me ? player : tank;
        const auto visual = m_tankVisuals.find(t.chassis->id);
        if (visual == m_tankVisuals.end())
            continue;
        glm::mat4 root = glm::translate(glm::mat4(1.0f), t.position);
        root = glm::rotate(root, t.hullYaw, glm::vec3(0, 1, 0));
        const render::NodePose poses[] = {
            {visual->second.turretNode, glm::rotate(glm::mat4(1.0f), t.aimYaw - t.hullYaw, glm::vec3(0, 1, 0))},
            {visual->second.barrelNode, glm::rotate(glm::mat4(1.0f), -t.aimPitch, glm::vec3(1, 0, 0))},
        };
        render::drawModel(m_renderer, visual->second.model, root, poses, teamTint(t.team));
    }

    // Projectiles and effects (unlit).
    for (const sim::Projectile& p : view.projectiles) {
        const glm::mat4 m = glm::scale(glm::translate(glm::mat4(1.0f), p.position), glm::vec3(p.radius * 2.5f));
        m_renderer.drawMesh(m_cube, m, {0.6f, 1.0f, 1.0f, 1.0f}, render::Material::Unlit);
    }
    for (const Effect& fx : m_effects) {
        const float t = fx.age / fx.duration;
        const glm::mat4 m = glm::scale(glm::translate(glm::mat4(1.0f), fx.position), glm::vec3(fx.size * (0.4f + t)));
        m_renderer.drawMesh(m_cube, m, glm::mix(fx.color, glm::vec4(0.3f, 0.3f, 0.3f, 1.0f), t),
                            render::Material::Unlit);
    }

    // Where the barrel is actually pointing (may differ from screen centre).
    const glm::vec3 muzzle = player.muzzle();
    const glm::vec3 aimDir = player.aimDirection();
    const glm::vec3 aimPoint = muzzle + aimDir * w.raycast(muzzle, aimDir, 300.0f, me);
    drawHud(m_lastViewProj, player, aimPoint);
}

void Game::drawHud(const glm::mat4& viewProj, const sim::Tank& player, glm::vec3 aimPoint)
{
    const glm::vec2 size = glm::vec2(m_renderer.pixelSize());
    const float scale = std::max(1.0f, size.y / 720.0f);

    // Crosshair at the projected aim point.
    const glm::vec4 clip = viewProj * glm::vec4(aimPoint, 1.0f);
    if (clip.w > 0.0f && player.alive) {
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        const glm::vec2 c{(ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y};
        const glm::vec4 color = m_hitMarker > 0.0f ? glm::vec4(1.0f, 0.25f, 0.2f, 1.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.9f);
        const float gap = 5.0f * scale, len = 9.0f * scale, w = 1.5f * scale;
        m_renderer.drawRect({c.x - gap - len, c.y - w}, {c.x - gap, c.y + w}, color);
        m_renderer.drawRect({c.x + gap, c.y - w}, {c.x + gap + len, c.y + w}, color);
        m_renderer.drawRect({c.x - w, c.y - gap - len}, {c.x + w, c.y - gap}, color);
        m_renderer.drawRect({c.x - w, c.y + gap}, {c.x + w, c.y + gap + len}, color);
    }

    // Hit points and capacitor bars, bottom left.
    const float barW = 260.0f * scale, barH = 12.0f * scale, margin = 24.0f * scale;
    auto bar = [&](float y, float fraction, glm::vec4 color) {
        const glm::vec2 lo{margin, y};
        m_renderer.drawRect(lo - glm::vec2(2 * scale), lo + glm::vec2(barW, barH) + glm::vec2(2 * scale),
                            {0.0f, 0.0f, 0.0f, 0.55f});
        m_renderer.drawRect(lo, lo + glm::vec2(barW * std::clamp(fraction, 0.0f, 1.0f), barH), color);
    };
    const sim::ChassisDef& c = *player.chassis;
    bar(size.y - margin - barH * 2.0f - 8.0f * scale, player.hitPoints / c.hitPoints, {0.35f, 0.85f, 0.35f, 0.95f});
    bar(size.y - margin - barH, player.charge / c.capacitor, {0.3f, 0.75f, 1.0f, 0.95f});

    // Respawn countdown while destroyed.
    if (!player.alive) {
        m_renderer.drawRect({0, 0}, size, {0.15f, 0.0f, 0.0f, 0.45f});
        const float fraction = 1.0f - player.respawnTimer / c.respawnTime;
        const glm::vec2 lo{size.x * 0.35f, size.y * 0.5f};
        m_renderer.drawRect(lo, {size.x * 0.65f, lo.y + barH}, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.drawRect(lo, {lo.x + size.x * 0.3f * fraction, lo.y + barH}, {1.0f, 1.0f, 1.0f, 0.9f});
    }
    if (!m_mouseCaptured && !m_options.autopilot)
        m_renderer.drawRect({0, 0}, size, {0.0f, 0.0f, 0.0f, 0.35f}); // mouse released: click to resume
}

} // namespace tg::client
