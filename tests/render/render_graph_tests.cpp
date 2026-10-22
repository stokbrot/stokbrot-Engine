// The render graph planner on synthetic graphs (Task 5.4b): culling, ordering, cycles and the exact barriers. No GPU needed.
#include "stok/render/render_graph.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

using namespace stok;

RgPass passOfPlan(const RenderGraph &graph, size_t position) { return graph.plan().passes[position].pass; }

std::vector<std::string> order(const RenderGraph &graph) {
    std::vector<std::string> names;
    for (const RgPassPlan &plan : graph.plan().passes) {
        names.push_back(graph.passName(plan.pass));
    }
    return names;
}

const RgBarrier *barrierFor(const RenderGraph &graph, const char *passName, RgResource resource) {
    for (const RgPassPlan &plan : graph.plan().passes) {
        if (graph.passName(plan.pass) == passName) {
            for (const RgBarrier &barrier : plan.barriers) {
                if (barrier.resource == resource) {
                    return &barrier;
                }
            }
        }
    }
    return nullptr;
}

GpuImageDesc desc(uint32_t size) {
    GpuImageDesc image;
    image.width = image.height = size;
    image.format = GpuFormat::Rgba16Float;
    image.usage = GpuImageUsage::ColorTarget | GpuImageUsage::Sampled;
    image.name = "transient";
    return image;
}

} // namespace

TEST_CASE("RenderGraph: the first use of an image is a layout change out of undefined, a write after write waits for the first") {
    RenderGraph graph;
    const RgResource image = graph.importImage("image");
    const RgPass a = graph.addPass("a", true);
    const RgPass b = graph.addPass("b", true);
    graph.use(a, image, RgAccess::ColorTarget, true);
    graph.use(b, image, RgAccess::ColorTarget);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    const RgBarrier *first = barrierFor(graph, "a", image);
    REQUIRE(first != nullptr);
    CHECK(first->srcLayout == RgAccess::None);
    CHECK(first->srcAccesses == 0);
    CHECK(first->dst == RgAccess::ColorTarget);
    const RgBarrier *second = barrierFor(graph, "b", image);
    REQUIRE(second != nullptr);
    CHECK(second->srcLayout == RgAccess::ColorTarget);
    CHECK(second->srcAccesses == rgBit(RgAccess::ColorTarget));
    CHECK(graph.plan().barriers == 2);
}

TEST_CASE("RenderGraph: a read after a write waits for the write and changes the layout, reads after that cost nothing") {
    RenderGraph graph;
    const RgResource image = graph.importImage("image");
    const RgPass write = graph.addPass("write", true);
    const RgPass read1 = graph.addPass("read1", true);
    const RgPass read2 = graph.addPass("read2", true);
    graph.use(write, image, RgAccess::ColorTarget, true);
    graph.use(read1, image, RgAccess::SampledRead);
    graph.use(read2, image, RgAccess::SampledRead);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    const RgBarrier *barrier = barrierFor(graph, "read1", image);
    REQUIRE(barrier != nullptr);
    CHECK(barrier->srcLayout == RgAccess::ColorTarget);
    CHECK(barrier->srcAccesses == rgBit(RgAccess::ColorTarget));
    CHECK(barrier->dst == RgAccess::SampledRead);
    CHECK(barrierFor(graph, "read2", image) == nullptr);
    CHECK(graph.plan().barriers == 2); // the first write and the first read
}

TEST_CASE("RenderGraph: a write after reads waits for every reader and for the earlier write") {
    RenderGraph graph;
    const RgResource image = graph.importImage("image");
    const RgPass write1 = graph.addPass("write1", true);
    const RgPass read = graph.addPass("read", true);
    const RgPass write2 = graph.addPass("write2", true);
    graph.use(write1, image, RgAccess::ColorTarget, true);
    graph.use(read, image, RgAccess::SampledRead);
    graph.use(write2, image, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    const RgBarrier *barrier = barrierFor(graph, "write2", image);
    REQUIRE(barrier != nullptr);
    CHECK((barrier->srcAccesses & rgBit(RgAccess::SampledRead)) != 0);
    CHECK((barrier->srcAccesses & rgBit(RgAccess::ColorTarget)) != 0);
    CHECK(barrier->srcLayout == RgAccess::None); // discard: the contents are not carried over
    CHECK(barrier->dst == RgAccess::ColorTarget);
}

TEST_CASE("RenderGraph: a write that keeps the contents carries the old layout") {
    RenderGraph graph;
    const RgResource image = graph.importImage("image");
    const RgPass blit = graph.addPass("blit", true);
    const RgPass ui = graph.addPass("ui", true);
    graph.use(blit, image, RgAccess::TransferDst, true);
    graph.use(ui, image, RgAccess::ColorTarget); // loads what the blit wrote
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    const RgBarrier *barrier = barrierFor(graph, "ui", image);
    REQUIRE(barrier != nullptr);
    CHECK(barrier->srcLayout == RgAccess::TransferDst);
    CHECK(barrier->srcAccesses == rgBit(RgAccess::TransferDst));
}

TEST_CASE("RenderGraph: buffers need a barrier only for a hazard, and exports reach their final access") {
    RenderGraph graph;
    const RgResource buffer = graph.importBuffer("readback", {}, RgAccess::HostRead);
    const RgPass copy = graph.addPass("copy");
    graph.use(copy, buffer, RgAccess::TransferDst, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    REQUIRE(graph.plan().passes.size() == 1); // the export makes the copy needed
    CHECK(graph.plan().passes[0].barriers.empty()); // a fresh buffer: nothing to wait for, no layout
    REQUIRE(graph.plan().finalBarriers.size() == 1);
    CHECK(graph.plan().finalBarriers[0].srcAccesses == rgBit(RgAccess::TransferDst));
    CHECK(graph.plan().finalBarriers[0].dst == RgAccess::HostRead);
    CHECK(graph.plan().finalStates[buffer].reads == rgBit(RgAccess::HostRead));
}

TEST_CASE("RenderGraph: passes nobody needs are culled, and what only they needed goes with them") {
    RenderGraph graph;
    const RgResource used = graph.importImage("used", {}, RgAccess::Present);
    const RgResource middle = graph.importImage("middle");
    const RgResource orphan = graph.importImage("orphan");
    const RgResource orphanInput = graph.importImage("orphan_input");
    const RgPass produce = graph.addPass("produce");
    const RgPass consume = graph.addPass("consume");
    const RgPass deadWriter = graph.addPass("dead_writer");
    const RgPass deadChain = graph.addPass("dead_chain");
    graph.use(produce, middle, RgAccess::ColorTarget, true);
    graph.use(consume, middle, RgAccess::SampledRead);
    graph.use(consume, used, RgAccess::TransferDst, true);
    graph.use(deadWriter, orphanInput, RgAccess::ColorTarget, true);
    graph.use(deadChain, orphanInput, RgAccess::SampledRead);
    graph.use(deadChain, orphan, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    CHECK(order(graph) == std::vector<std::string>{"produce", "consume"});
    CHECK(graph.plan().culled == 2);
}

TEST_CASE("RenderGraph: a kept pass runs even when nothing reads its result") {
    RenderGraph graph;
    const RgResource image = graph.importImage("image");
    const RgPass scene = graph.addPass("scene", true);
    const RgPass dead = graph.addPass("dead");
    graph.use(scene, image, RgAccess::ColorTarget, true);
    const RgResource other = graph.importImage("other");
    graph.use(dead, other, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    CHECK(order(graph) == std::vector<std::string>{"scene"});
    CHECK(graph.plan().culled == 1);
}

TEST_CASE("RenderGraph: declaration order is kept, an explicit after reorders, a data dependency keeps its order") {
    {
        RenderGraph graph;
        const RgPass a = graph.addPass("a", true);
        const RgPass b = graph.addPass("b", true);
        const RgPass c = graph.addPass("c", true);
        (void)a;
        (void)c;
        graph.after(a, b); // a after b
        std::string error;
        REQUIRE_MESSAGE(graph.compile(&error), error);
        CHECK(order(graph) == std::vector<std::string>{"b", "a", "c"});
    }
    {
        RenderGraph graph;
        const RgResource image = graph.importImage("image");
        const RgPass write = graph.addPass("write", true);
        const RgPass read = graph.addPass("read", true);
        graph.use(write, image, RgAccess::ColorTarget, true);
        graph.use(read, image, RgAccess::SampledRead);
        std::string error;
        REQUIRE_MESSAGE(graph.compile(&error), error);
        CHECK(order(graph) == std::vector<std::string>{"write", "read"});
    }
}

TEST_CASE("RenderGraph: cycles are refused and named") {
    {
        RenderGraph graph;
        const RgPass a = graph.addPass("a", true);
        const RgPass b = graph.addPass("b", true);
        graph.after(a, b);
        graph.after(b, a);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("cycle") != std::string::npos);
        CHECK(error.find("'a'") != std::string::npos);
        CHECK(error.find("'b'") != std::string::npos);
    }
    {
        // the data says write before read, the explicit edge says the opposite
        RenderGraph graph;
        const RgResource image = graph.importImage("image");
        const RgPass write = graph.addPass("write", true);
        const RgPass read = graph.addPass("read", true);
        graph.use(write, image, RgAccess::ColorTarget, true);
        graph.use(read, image, RgAccess::SampledRead);
        graph.after(write, read);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("cycle") != std::string::npos);
    }
}

TEST_CASE("RenderGraph: a state carried from one frame to the next makes the first use wait for the last one") {
    RgState carried;
    {
        RenderGraph frame;
        const RgResource image = frame.importImage("image");
        const RgPass write = frame.addPass("write", true);
        const RgPass read = frame.addPass("read", true);
        frame.use(write, image, RgAccess::ColorTarget, true);
        frame.use(read, image, RgAccess::TransferSrc);
        std::string error;
        REQUIRE_MESSAGE(frame.compile(&error), error);
        carried = frame.plan().finalStates[image];
        CHECK(carried.layout == RgAccess::TransferSrc);
    }
    RenderGraph next;
    const RgResource image = next.importImage("image", carried);
    const RgPass write = next.addPass("write", true);
    next.use(write, image, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(next.compile(&error), error);
    const RgBarrier *barrier = barrierFor(next, "write", image);
    REQUIRE(barrier != nullptr);
    CHECK((barrier->srcAccesses & rgBit(RgAccess::TransferSrc)) != 0); // the old read must finish before the new write
    CHECK((barrier->srcAccesses & rgBit(RgAccess::ColorTarget)) != 0);
    CHECK(barrier->srcLayout == RgAccess::None);
}

TEST_CASE("RenderGraph: the acquired swapchain image is waited for, and presented at the end") {
    RenderGraph graph;
    RgState acquired;
    acquired.reads = rgBit(RgAccess::ExternalWait);
    const RgResource swapchain = graph.importImage("swapchain", acquired, RgAccess::Present);
    const RgPass blit = graph.addPass("blit");
    graph.use(blit, swapchain, RgAccess::TransferDst, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    const RgBarrier *barrier = barrierFor(graph, "blit", swapchain);
    REQUIRE(barrier != nullptr);
    CHECK(barrier->srcAccesses == rgBit(RgAccess::ExternalWait));
    CHECK(barrier->srcLayout == RgAccess::None);
    REQUIRE(graph.plan().finalBarriers.size() == 1);
    CHECK(graph.plan().finalBarriers[0].srcLayout == RgAccess::TransferDst);
    CHECK(graph.plan().finalBarriers[0].dst == RgAccess::Present);
}

TEST_CASE("RenderGraph: transient images are counted when a pass that runs uses them") {
    RenderGraph graph;
    const RgResource target = graph.importImage("target", {}, RgAccess::Present);
    const RgResource used = graph.addTransientImage("used", desc(64));
    const RgResource unused = graph.addTransientImage("unused", desc(64));
    const RgPass draw = graph.addPass("draw");
    const RgPass post = graph.addPass("post");
    const RgPass dead = graph.addPass("dead");
    graph.use(draw, used, RgAccess::ColorTarget, true);
    graph.use(post, used, RgAccess::SampledRead);
    graph.use(post, target, RgAccess::ColorTarget, true);
    graph.use(dead, unused, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    CHECK(graph.plan().transients == 1);
    CHECK(graph.plan().culled == 1);
    CHECK(graph.isTransient(used));
    CHECK(graph.transientDesc(used).width == 64);
    CHECK(passOfPlan(graph, 0) == draw);
}

TEST_CASE("RenderGraph: a synthetic pass needs no hand-written barrier") {
    // the roadmap's done-when: a pass added to the graph reading the scene colour and writing a new image gets its barriers from the declaration
    RenderGraph graph;
    const RgResource scene = graph.importImage("scene");
    const RgResource bloom = graph.addTransientImage("bloom", desc(32));
    const RgResource target = graph.importImage("target", {}, RgAccess::Present);
    const RgPass drawScene = graph.addPass("scene", true);
    const RgPass downsample = graph.addPass("downsample");
    const RgPass resolve = graph.addPass("resolve");
    graph.use(drawScene, scene, RgAccess::ColorTarget, true);
    graph.use(downsample, scene, RgAccess::SampledRead);
    graph.use(downsample, bloom, RgAccess::ColorTarget, true);
    graph.use(resolve, bloom, RgAccess::SampledRead);
    graph.use(resolve, scene, RgAccess::SampledRead);
    graph.use(resolve, target, RgAccess::ColorTarget, true);
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    CHECK(order(graph) == std::vector<std::string>{"scene", "downsample", "resolve"});
    const RgBarrier *sceneToSample = barrierFor(graph, "downsample", scene);
    REQUIRE(sceneToSample != nullptr);
    CHECK(sceneToSample->dst == RgAccess::SampledRead);
    CHECK(sceneToSample->srcLayout == RgAccess::ColorTarget);
    CHECK(barrierFor(graph, "resolve", scene) == nullptr); // already readable
    const RgBarrier *bloomToSample = barrierFor(graph, "resolve", bloom);
    REQUIRE(bloomToSample != nullptr);
    CHECK(bloomToSample->srcLayout == RgAccess::ColorTarget);
}

TEST_CASE("RenderGraph: invalid declarations are refused with the pass and resource named") {
    {
        RenderGraph graph;
        const RgResource image = graph.importImage("image");
        const RgPass pass = graph.addPass("twice", true);
        graph.use(pass, image, RgAccess::ColorTarget);
        graph.use(pass, image, RgAccess::SampledRead);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("twice") != std::string::npos);
        CHECK(error.find("'image'") != std::string::npos);
    }
    {
        RenderGraph graph;
        const RgResource buffer = graph.importBuffer("buffer");
        const RgPass pass = graph.addPass("wrong", true);
        graph.use(pass, buffer, RgAccess::ColorTarget);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("buffer") != std::string::npos);
    }
    {
        RenderGraph graph;
        const RgResource image = graph.importImage("image");
        const RgPass pass = graph.addPass("discarding_reader", true);
        graph.use(pass, image, RgAccess::SampledRead, true);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("discards") != std::string::npos);
    }
    {
        RenderGraph graph;
        const RgPass pass = graph.addPass("missing", true);
        graph.use(pass, 7, RgAccess::ColorTarget);
        std::string error;
        CHECK_FALSE(graph.compile(&error));
        CHECK(error.find("does not exist") != std::string::npos);
    }
}
