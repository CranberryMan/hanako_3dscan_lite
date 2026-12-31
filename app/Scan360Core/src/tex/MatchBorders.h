#pragma once
// Final local correction for discontinuities between two camera projections.
// Use the exact bilinear taps the renderer will see. Correct the residual
// only on the shared edge; do not blur the interior of either patch.
void MatchBorders(const colmap::PlyMesh& mesh, const FaceAdjacency& adj,
                  const std::vector<Eigen::Vector3f>& normals, TexResult& result,
                  const std::vector<uint8_t>& baked,
                  const std::function<void()>& check) {
    struct SamplePoint {
        float weights[4]{};
        uint8_t* pixels[4]{};
        float norm=0;
        Eigen::Vector3f color=Eigen::Vector3f::Zero();
        void adjust(const Eigen::Vector3f& delta) {
            for (int j=0;j<4;++j) if (weights[j]>0)
                for (int k=0;k<3;++k)
                    pixels[j][k]=cv::saturate_cast<uchar>(pixels[j][k]+weights[j]*delta[k]);
        }
    };
    const auto texel = [&](size_t fi,int k) {
        const auto* uv=result.faceUvs.data()+6*fi+2*k;
        return Eigen::Vector2f(uv[0]*result.atlas.cols-.5f, (1-uv[1])*result.atlas.rows-.5f);
    };
    const auto gather = [&](const Eigen::Vector2f& p, SamplePoint& s) {
        const int x=int(p.x()), y=int(p.y()), wide=result.atlas.cols;
        const float dx=p.x()-x, dy=p.y()-y;
        float sum=0;
        for (int j=0;j<4;++j) {
            const size_t offset=size_t(y+j/2)*wide+x+j%2;
            if (!baked[offset]) continue;
            s.pixels[j]=result.atlas.data+3*offset;
            s.weights[j]=(j%2 ? dx : 1-dx)*(j/2 ? dy : 1-dy);
            sum+=s.weights[j];
        }
        if (sum<.2f) return false;
        for (int j=0;j<4;++j) if (s.weights[j]>0) {
            const float w=s.weights[j]/=sum;
            s.norm+=w*w;
            for (int k=0;k<3;++k) s.color[k]+=w*s.pixels[j][k];
        }
        return true;
    };
    for (size_t f=0;f<mesh.faces.size();++f) {
        if (!(f%8192)) check();
        if (result.faceView[f]<0) continue;
        const auto a=FaceIdx(mesh.faces[f]);
        for (auto n:adj[f]) {
            if (n<=f || result.faceView[n]<0 || result.faceView[f]==result.faceView[n]) continue;
            const float cosine=normals[f].dot(normals[n]);
            if (cosine<.42f) continue;
            const auto b=FaceIdx(mesh.faces[n]);
            Eigen::Vector2f v[2],w[2];
            int shared=0;
            for (int i=0;i<3;++i) for (int j=0;j<3;++j) if (a[i]==b[j] && shared<2) {
                v[shared]=texel(f,i);
                w[shared++]=texel(n,j);
            }
            if (shared!=2) continue;
            const int steps=std::clamp(int(std::ceil(std::max((v[0]-v[1]).norm(),(w[0]-w[1]).norm()))),1,128);
            for (int j=0;j<steps;++j) {
                const float t=(j+.5f)/steps;
                SamplePoint l,r;
                if (!gather((1-t)*v[0]+t*v[1],l) || !gather((1-t)*w[0]+t*w[1],r)) continue;
                const Eigen::Vector3f delta=(r.color-l.color).cwiseMax(-36.f).cwiseMin(36.f)
                    * (std::min(.85f,cosine)/(l.norm+r.norm));
                l.adjust(delta);
                r.adjust(-delta);
            }
        }
    }
}
