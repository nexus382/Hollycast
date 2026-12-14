/*
	Copyright 2021 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
#include <d3d11.h>
#include "dx11_shaders.h"

#include <vector>

class Quad
{
public:
	// Post-processing may expose up to 256 scalar controls in addition to its
	// eight frame-metadata scalars. Other quad users upload only their own prefix.
	static constexpr size_t ConstantBufferBytes = sizeof(float) * 268;

	void init(const ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext> deviceContext, DX11Shaders *shaders)
	{
		this->device = device;
		this->deviceContext = deviceContext;
		this->shaders = shaders;

		vertexShader = shaders->getQuadVertexShader(false);
		rotateVertexShader = shaders->getQuadVertexShader(true);
		pixelShader = shaders->getQuadPixelShader();

		// Input layout
		D3D11_INPUT_ELEMENT_DESC layout[]
		{
			{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 2 * sizeof(float),  D3D11_INPUT_PER_VERTEX_DATA, 0 },
		};
		ComPtr<ID3DBlob> blob = shaders->getQuadVertexShaderBlob();
		if (FAILED(device->CreateInputLayout(layout, std::size(layout), blob->GetBufferPointer(), blob->GetBufferSize(), &inputLayout.get())))
			WARN_LOG(RENDERER, "Input layout creation failed");

		// Rasterizer state
		{
			D3D11_RASTERIZER_DESC desc{};
			desc.FillMode = D3D11_FILL_SOLID;
			desc.CullMode = D3D11_CULL_NONE;
			desc.ScissorEnable = false;
			desc.DepthClipEnable = true;
			device->CreateRasterizerState(&desc, &rasterizerState.get());
			desc.ScissorEnable = true;
			device->CreateRasterizerState(&desc, &scissorRasterizerState.get());
		}
		// Depth-stencil state
		{
			D3D11_DEPTH_STENCIL_DESC desc{};
			desc.DepthEnable = false;
			desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
			desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
			desc.StencilEnable = false;
			desc.FrontFace.StencilFailOp = desc.FrontFace.StencilDepthFailOp = desc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
			desc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
			desc.BackFace = desc.FrontFace;
			device->CreateDepthStencilState(&desc, &depthStencilState.get());
	    }
		// Vertex buffer
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = sizeof(float) * 4 * 4;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		    device->CreateBuffer(&desc, nullptr, &vertexBuffer.get());
		}
		// Constant buffer
		{
			D3D11_BUFFER_DESC desc{};
			// Post-processing supplies 48 bytes of frame data and 256 floats of parameters;
			// ordinary quad draws write their four-float color at the beginning.
			desc.ByteWidth = ConstantBufferBytes;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		    device->CreateBuffer(&desc, nullptr, &constantBuffer.get());
		}
	}

	void draw(ComPtr<ID3D11ShaderResourceView>& texView, ComPtr<ID3D11SamplerState> sampler, const float *color = nullptr,
			float x = -1.f, float y = -1.f, float w = 2.f, float h = 2.f, bool rotate = false,
			const D3D11_RECT *scissor = nullptr)
	{
		static const float white[] = { 1.f, 1.f, 1.f, 1.f };
		drawInternal(texView, sampler, pixelShader, color == nullptr ? white : color, sizeof(white), x, y, w, h, rotate, scissor);
	}

	void drawWithPixelShader(ComPtr<ID3D11ShaderResourceView>& texView, ComPtr<ID3D11SamplerState> sampler,
			ID3D11PixelShader *customPixelShader, const void *constants, size_t constantsSize)
	{
		drawInternal(texView, sampler, customPixelShader, constants, constantsSize, -1.f, -1.f, 2.f, 2.f, false);
	}

	void drawWithPixelShader(const std::vector<ComPtr<ID3D11ShaderResourceView>>& textureViews,
			const std::vector<ComPtr<ID3D11SamplerState>>& samplers, ID3D11PixelShader *customPixelShader,
			const void *constants, size_t constantsSize)
	{
		drawWithShaders(textureViews, samplers, nullptr, customPixelShader, constants, constantsSize);
	}

	void drawWithShaders(const std::vector<ComPtr<ID3D11ShaderResourceView>>& textureViews,
			const std::vector<ComPtr<ID3D11SamplerState>>& samplers, ID3D11VertexShader *customVertexShader,
			ID3D11PixelShader *customPixelShader, const void *constants, size_t constantsSize, UINT vertexCount = 4, ID3D11DepthStencilState *stencil = nullptr, UINT stencilReference = 0,
			D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, bool generatedVertices = false)
	{
		if (textureViews.empty() || textureViews.size() != samplers.size()
				|| textureViews.size() > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) {
			WARN_LOG(RENDERER, "Quad requires matching non-empty texture and sampler lists");
			return;
		}
		ID3D11ShaderResourceView *views[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] {};
		ID3D11SamplerState *states[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] {};
		for (size_t index = 0; index < textureViews.size(); ++index) {
			views[index] = textureViews[index];
			states[index] = samplers[index];
		}
		drawInternal(views, states, static_cast<UINT>(textureViews.size()), customVertexShader, customPixelShader, constants, constantsSize,
				-1.f, -1.f, 2.f, 2.f, false, vertexCount, stencil, stencilReference, topology, generatedVertices);
	}

private:
	void drawInternal(ComPtr<ID3D11ShaderResourceView>& texView, ComPtr<ID3D11SamplerState> sampler,
			ID3D11PixelShader *customPixelShader, const void *constants, size_t constantsSize,
			float x, float y, float w, float h, bool rotate, const D3D11_RECT *scissor = nullptr)
	{
		ID3D11ShaderResourceView *view = texView;
		ID3D11SamplerState *state = sampler;
		drawInternal(&view, &state, 1, nullptr, customPixelShader, constants, constantsSize, x, y, w, h, rotate,
				4, nullptr, 0, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, false, scissor);
	}

	void drawInternal(ID3D11ShaderResourceView *const *textureViews,
			ID3D11SamplerState *const *samplers, UINT inputCount, ID3D11VertexShader *customVertexShader, ID3D11PixelShader *customPixelShader,
			const void *constants, size_t constantsSize, float x, float y, float w, float h, bool rotate, UINT vertexCount = 4, ID3D11DepthStencilState *stencil = nullptr, UINT stencilReference = 0,
			D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, bool generatedVertices = false,
			const D3D11_RECT *scissor = nullptr)
	{
		if (constantsSize > ConstantBufferBytes) {
			WARN_LOG(RENDERER, "Quad constant data exceeds the allocated constant buffer");
			return;
		}
		// Vertex buffer
		Vertex vertices[4] {
			{ x,     y,     0.f, 1.f },
			{ x,     y + h, 0.f, 0.f },
			{ x + w, y,     1.f, 1.f },
			{ x + w, y + h, 1.f, 0.f },
		};
		D3D11_MAPPED_SUBRESOURCE mappedSubRes{};
		if (FAILED(deviceContext->Map(vertexBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedSubRes))) {
			WARN_LOG(RENDERER, "Unable to map quad vertices");
			return;
		}
		memcpy(mappedSubRes.pData, vertices, sizeof(vertices));
		deviceContext->Unmap(vertexBuffer, 0);
	    unsigned int stride = sizeof(Vertex);
	    unsigned int offset = 0;
		// Native effect stages generate their fullscreen triangle from SV_VertexID.
		deviceContext->IASetInputLayout(generatedVertices ? nullptr : inputLayout.get());
		deviceContext->IASetVertexBuffers(0, 1, &vertexBuffer.get(), &stride, &offset);

		// Render states
		deviceContext->OMSetDepthStencilState(stencil != nullptr ? stencil : static_cast<ID3D11DepthStencilState *>(depthStencilState), stencilReference);
		deviceContext->RSSetState(scissor != nullptr ? scissorRasterizerState : rasterizerState);
		if (scissor != nullptr)
			deviceContext->RSSetScissorRects(1, scissor);
		deviceContext->IASetPrimitiveTopology(topology);
		deviceContext->VSSetShader(customVertexShader != nullptr ? customVertexShader : (rotate ? rotateVertexShader : vertexShader), nullptr, 0);
		deviceContext->PSSetShader(customPixelShader, nullptr, 0);
		deviceContext->GSSetShader(nullptr, nullptr, 0);
		deviceContext->HSSetShader(nullptr, nullptr, 0);
		deviceContext->DSSetShader(nullptr, nullptr, 0);
		deviceContext->CSSetShader(nullptr, nullptr, 0);

		D3D11_MAPPED_SUBRESOURCE mappedSubres;
		if (FAILED(deviceContext->Map(constantBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedSubres))) {
			WARN_LOG(RENDERER, "Unable to map quad uniforms");
			return;
		}
		memcpy(mappedSubres.pData, constants, constantsSize);
		deviceContext->Unmap(constantBuffer, 0);
		deviceContext->PSSetConstantBuffers(0, 1, &constantBuffer.get());
		deviceContext->VSSetConstantBuffers(0, 1, &constantBuffer.get());

		// Bind every declared shader input contiguously from slot zero. The shader-chain
		// compiler assigns slots this way so resource views and samplers always agree.
		deviceContext->PSSetShaderResources(0, inputCount, textureViews);
		deviceContext->PSSetSamplers(0, inputCount, samplers);
		// Custom post-processing vertex stages may sample the same graph resources.
		// Binding both stages keeps Slang and ReShade behavior identical to Vulkan/GL.
		deviceContext->VSSetShaderResources(0, inputCount, textureViews);
		deviceContext->VSSetSamplers(0, inputCount, samplers);
		deviceContext->Draw(vertexCount, 0);
	}
	struct Vertex {
		float x, y, u, v;
	};

	DX11Shaders *shaders = nullptr;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> deviceContext;
	ComPtr<ID3D11InputLayout> inputLayout;
	ComPtr<ID3D11Buffer> vertexBuffer;
	ComPtr<ID3D11Buffer> constantBuffer;
	ComPtr<ID3D11RasterizerState> rasterizerState;
	ComPtr<ID3D11RasterizerState> scissorRasterizerState;
	ComPtr<ID3D11DepthStencilState> depthStencilState;
	ComPtr<ID3D11VertexShader> vertexShader;
	ComPtr<ID3D11VertexShader> rotateVertexShader;
	ComPtr<ID3D11PixelShader> pixelShader;
};
